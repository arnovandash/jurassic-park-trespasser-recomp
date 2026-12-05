#include "linux_ui_canvas.h"

#include <string.h>

#include "active_profile.h"
#include "guest_memory.h"
#include "jpt_sync.h"
#include "linux_d3d.h"
#include "linux_frontend.h"
#include "linux_gdi32.h"
#include "linux_screen.h"
#include "ui_canvas_platform.h"

#define DISPLAY_OBJECT GVA(0x0073DC40)
#define DISPLAY_RELEASED GVA(0x00669B90)
#define RECT_BYTES 16u

uint32_t ui_host_object(uint32_t size) { return gm_heap_alloc(size, 1); }
void ui_host_object_free(uint32_t va) { gm_heap_free(va); }
uint32_t ui_host_screen_dc(void) { return lx_gdi_screen_dc(); }
void ui_host_release_dc(uint32_t dc) { lx_gdi_release_dc(dc); }

void ui_host_thiscall(uint32_t va, uint32_t self, const uint32_t* args, int count) { guest_call_keep(va, self, args, count, NULL); }

uint32_t ui_host_rect(const int32_t rect[4]) {
    const uint32_t va = gm_heap_alloc(RECT_BYTES, 0);
    if (va) memcpy((void*)ADDR(va), rect, RECT_BYTES);
    return va;
}

void ui_host_rect_release(uint32_t va) { gm_heap_free(va); }
int ui_host_hardware(void) { return lx_d3d_hardware(); }
void ui_host_set_canvas(int on) { lx_screen_set_ui_canvas(on); }

void ui_host_set_layer(const uint16_t* bits, long pitch, int guest_w, int guest_h) {
    lx_frontend_set_ui_layer(bits, pitch, guest_w, guest_h);
}

/* lx_host_ui_loop already drives the loading screen; there is no Video Test here. */
void ui_host_frame_begin(void) {}

/* The game's own blit draws the frozen picture. */
int ui_host_draw_still(uint32_t surface, const uint16_t* bits, long pitch, int w, int h) {
    (void)surface; (void)bits; (void)pitch; (void)w; (void)h;
    return 0;
}

uint64_t ui_host_ms(void) { return jpt_time_ms(); }

int guest_display_built(void) {
    uint32_t display = 0;
    return guest_read32(DISPLAY_OBJECT, &display) && display && display != DISPLAY_RELEASED;
}

guest_wnd_t guest_ui_window_kind(uint32_t window) {
    uint32_t vtable = 0;
    return window && guest_read32(window, &vtable) ? guest_ui_model_kind(jpt_gva_table(), vtable) : GUEST_WND_NONE;
}

void lx_ui_canvas_install(void) {
    ui_canvas_install();
    lx_screen_set_present_hold(ui_canvas_present_held);
    lx_d3d_set_blt_writes_only(ui_screen_blt_writes_only);
}

void lx_ui_canvas_remove(void) {
    lx_screen_set_present_hold(NULL);
    lx_screen_set_ui_canvas(0);
    lx_d3d_set_blt_writes_only(NULL);
    ui_canvas_reset();
}
