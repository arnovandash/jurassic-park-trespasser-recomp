#include "linux_mouse.h"

#include <stdlib.h>
#include <string.h>

#include "active_profile.h"
#include "debug_menu.h"
#include "linux_guest_ui.h"
#include "linux_log.h"
#include "jpt_display.h"
#include "linux_screen.h"
#include "linux_shutdown.h"
#include "linux_user32.h"
#include "linux_window.h"

static struct {
    int focused;
    int count;
    input_state_t state;
    int relative, cursor_hidden;
    int applied;
    int relative_mismatch_logged;
    int first_relative_logged;
    int left_press_logged, left_read_logged;
    int travel_valid, travel_x, travel_y;
    guest_ui_view_t view;
    float sensitivity;
    mouse_scale_t scale;
    lx_mouse_stats_t stats;
    int stats_logging;
} S = { .focused = 1, .state = INPUT_MENU, .sensitivity = 1.0f };

void lx_mouse_reset(void) {
    memset(&S, 0, sizeof S);
    S.focused = 1;
    S.state = INPUT_MENU;
    S.sensitivity = 1.0f;
}

static int stats_wanted(void) {
    const char* value = getenv("JPT_INPUT_STATS");
    return value && *value && *value != '0';
}

void lx_mouse_note(lx_mouse_note_t kind) {
    switch (kind) {
    case LX_MN_RAW_MOTION: S.stats.raw_motions++; break;
    case LX_MN_ABSOLUTE_MOTION: S.stats.absolute_motions++; break;
    case LX_MN_RELATIVE_MOTION: S.stats.relative_motions++; break;
    case LX_MN_BUTTON: S.stats.buttons++; break;
    case LX_MN_WHEEL: S.stats.wheels++; break;
    }
}

void lx_mouse_stats(lx_mouse_stats_t* out) { *out = S.stats; }

void lx_mouse_log_summary(void) {
    if (!stats_wanted()) return;
    lx_log("Linux input", "mouse: %u SDL motions (%u absolute, %u relative reached the guest), %u button events, %u wheel events, %u context switches",
           S.stats.raw_motions, S.stats.absolute_motions, S.stats.relative_motions, S.stats.buttons, S.stats.wheels, S.stats.context_switches);
}

void lx_mouse_set_sensitivity(float value) {
    S.sensitivity = value;
    memset(&S.scale, 0, sizeof S.scale);
}

void lx_mouse_set_focus(int focused) {
    S.focused = focused != 0;
    S.travel_valid = 0;
    lx_mouse_update();
}

int lx_mouse_focused(void) { return S.focused; }

void lx_mouse_set_cursor_count(int count) {
    S.count = count;
    lx_mouse_update();
}

static input_state_t derive(void) {
    input_signals_t signals;
    memset(&signals, 0, sizeof signals);
    lx_guest_ui_probe(&S.view);
    signals.shutdown = lx_shutdown_state() >= LX_QUIT_REQUESTED;
    signals.focused = S.focused;
    signals.ui = S.view.ui == GUEST_UI_GAMEPLAY && debug_menu_visible() ? GUEST_UI_MENU : S.view.ui;
    return input_state_from(&signals);
}

/* Leaving the virtual cursor the game reads the real pointer again, as GetCursorPos does on Windows; SDL has just put it back. */
static void adopt_real_pointer(void) {
    lx_window_backend_t* b = lx_window_backend();
    int cx, cy, gx, gy;
    if (b->pointer_position && b->pointer_position(b, &cx, &cy) && lx_screen_client_to_guest(cx, cy, &gx, &gy)) lx_user32_cursor_set(gx, gy);
}

void lx_mouse_update(void) {
    lx_window_backend_t* b = lx_window_backend();
    input_state_t before = S.state, state = derive();
    int relative = input_captured(state), hidden = input_hide_pointer(state, S.count < 0), changed = 0;
    int effective = S.relative;
    long x, y;
    int width, height, client_w = 0, client_h = 0;
    lx_display_mode_t mode = lx_screen_mode();
    if (state != before) S.travel_valid = 0;
    if (!lx_screen_window_is_open()) {
        S.state = state;
        return;
    }
    width = mode.width, height = mode.height;
    if (lx_screen_canvas_active()) width = JPT_UI_CANVAS_W, height = JPT_UI_CANVAS_H;
    lx_screen_window_client(&client_w, &client_h);
    if (relative != S.relative || !S.applied) {
        b->set_relative_mouse(b, relative);
        effective = b->relative_mouse ? b->relative_mouse(b) : relative;
        if (effective != S.relative) {
            S.relative = effective;
            changed = 1;
        }
        if (effective != relative) {
            if (!S.relative_mismatch_logged) {
                lx_log("Linux mouse", "relative requested=%d effective=%d (focused=%d, %s, guest=%dx%d, host=%dx%d)",
                       relative, effective, S.focused, input_state_name(state), width, height, client_w, client_h);
                S.relative_mismatch_logged = 1;
            }
        } else {
            S.relative_mismatch_logged = 0;
        }
    }
    if (hidden != S.cursor_hidden || !S.applied) {
        b->set_cursor_visible(b, !hidden);
        S.cursor_hidden = hidden;
        changed = 1;
    }
    S.state = state;
    if (state != before && S.applied) {
        S.stats.context_switches++;
        memset(&S.scale, 0, sizeof S.scale);
        S.first_relative_logged = 0;
        S.left_press_logged = S.left_read_logged = 0;
        changed = 1;
        lx_mouse_log_summary();
    }
    if (lx_user32_cursor_get(&x, &y) && pointer_recapture(before, state, &x, &y, width, height)) lx_user32_cursor_set((int)x, (int)y);
    else if (S.applied && input_cursor_virtual(before) && !input_cursor_virtual(state)) adopt_real_pointer();
    if (changed && S.applied)
        lx_log("Linux mouse", "relative %s (requested=%d effective=%d), pointer %s (focused=%d, %s, %s in front, guest=%dx%d, host=%dx%d)",
               S.relative ? "on" : "off", relative, S.relative, S.cursor_hidden ? "hidden" : "shown", S.focused, input_state_name(state),
               guest_ui_model_class_name(jpt_gva_table(), S.view.top_vtable), width, height, client_w, client_h);
    S.applied = 1;
}

int lx_mouse_motion(long dx, long dy, long* x, long* y) {
    long sx = dx, sy = dy;
    int moved;
    if (input_captured(S.state)) mouse_scale_counts(&S.scale, S.sensitivity, dx, dy, &sx, &sy);
    moved = pointer_add_relative(S.state, x, y, sx, sy);
    if (moved && !S.first_relative_logged) {
        S.first_relative_logged = 1;
        lx_log("Linux mouse", "relative motion reached guest (dx=%ld dy=%ld -> cursor=%ld,%ld)", sx, sy, *x, *y);
    }
    return moved;
}

void lx_mouse_left_button(int by_game) {
    int* logged = by_game ? &S.left_read_logged : &S.left_press_logged;
    if (*logged || !input_captured(S.state) || (by_game && !S.left_press_logged)) return;
    *logged = 1;
    lx_log("Linux mouse", by_game ? "left button read by the game" : "left button reached guest");
}

void lx_mouse_pad_motion(int dx, int dy) {
    long x, y;
    lx_mouse_update();
    lx_user32_cursor_get(&x, &y);
    if (pointer_add_relative(S.state, &x, &y, dx, dy)) lx_user32_cursor_set((int)x, (int)y);
}

int lx_mouse_travel(int x, int y, int* dx, int* dy) {
    int known = S.travel_valid;
    if (input_captured(S.state)) return 0;
    *dx = x - S.travel_x, *dy = y - S.travel_y;
    S.travel_x = x, S.travel_y = y, S.travel_valid = 1;
    return known;
}

int lx_mouse_cursor_virtual(void) { return input_cursor_virtual(S.state); }

void lx_mouse_snapshot(lx_mouse_snapshot_t* out) {
    memset(out, 0, sizeof *out);
    out->state = S.state;
    out->ui = S.view.ui;
    out->top_kind = S.view.kind;
    out->focused = S.focused;
    out->relative = S.relative;
    out->cursor_hidden = S.cursor_hidden;
    out->game_cursor_hidden = S.count < 0;
    out->guest_capture = (int)lx_user32_capture();
    out->guest_clip = lx_user32_clipped();
    out->left_press_logged = S.left_press_logged;
    out->left_read_logged = S.left_read_logged;
}
