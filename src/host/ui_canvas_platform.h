/* What the UI canvas needs from the host: Windows x86 hands it to the Direct3D 11 renderer (inline here); the 64-bit host
 * composes it over the guest frame (src/linux/linux_ui_canvas.c). */
#ifndef JPT_UI_CANVAS_PLATFORM_H
#define JPT_UI_CANVAS_PLATFORM_H

#include <stdint.h>

#include "guest_abi.h"
#include "guest_va.h"

void ui_canvas_install(void);
void ui_canvas_reset(void);
int ui_canvas_present_held(void);
int ui_screen_blt_writes_only(void);

#ifndef JPT_NATIVE32
/* A zeroed guest object; 0 when out of memory. */
uint32_t ui_host_object(uint32_t size);
void ui_host_object_free(uint32_t va);
uint32_t ui_host_screen_dc(void);
void ui_host_release_dc(uint32_t dc);
void ui_host_thiscall(uint32_t va, uint32_t self, const uint32_t* args, int count);
/* A guest copy of a clipped source rect; 0 when out of memory. */
uint32_t ui_host_rect(const int32_t rect[4]);
void ui_host_rect_release(uint32_t va);
int ui_host_hardware(void);
void ui_host_set_canvas(int on);
void ui_host_set_layer(const uint16_t* bits, long pitch, int guest_w, int guest_h);
void ui_host_frame_begin(void);
int ui_host_draw_still(uint32_t surface, const uint16_t* bits, long pitch, int w, int h);
uint64_t ui_host_ms(void);
int guest_display_built(void);
guest_wnd_t guest_ui_window_kind(uint32_t window);
#else
#include <stdlib.h>

#include "host.h"
#include "loading_hd.h"

static inline uint32_t ui_host_object(uint32_t size) { return (uint32_t)(uintptr_t)calloc(1, size); }
static inline void ui_host_object_free(uint32_t va) { free((void*)(uintptr_t)va); }
static inline uint32_t ui_host_screen_dc(void) { return (uint32_t)(uintptr_t)GetDC(NULL); }
static inline void ui_host_release_dc(uint32_t dc) { ReleaseDC(NULL, (HDC)(uintptr_t)dc); }
static inline void ui_host_thiscall(uint32_t va, uint32_t self, const uint32_t* args, int count) {
    recomp_func_t f = recomp_lookup(va);
    uint32_t ecx = g_ecx;
    for (int i = count - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, RECOMP_RETADDR);
    g_ecx = self;
    f();
    g_ecx = ecx;
}
static inline uint32_t ui_host_rect(const int32_t rect[4]) { return (uint32_t)(uintptr_t)rect; }
static inline void ui_host_rect_release(uint32_t va) { (void)va; }
static inline int ui_host_hardware(void) { return d3dr_hardware(); }
static inline void ui_host_set_canvas(int on) { window_host_set_ui_canvas(on); }
static inline void ui_host_set_layer(const uint16_t* bits, long pitch, int guest_w, int guest_h) {
    d3dr_set_ui_layer(bits, pitch, guest_w, guest_h);
}
static inline void ui_host_frame_begin(void) {
    video_test_ui_frame();
    loading_hd_ui_frame();
}
static inline int ui_host_draw_still(uint32_t surface, const uint16_t* bits, long pitch, int w, int h) {
    return d3dr_draw_still_picture((void*)(uintptr_t)surface, bits, pitch, w, h);
}
static inline uint64_t ui_host_ms(void) { return GetTickCount64(); }
#endif

#endif
