/* What the Direct3D 11 renderer asks of its host (render_host.h, d3d_legacy.h), on the 64-bit Windows host. The guest's
 * DirectDraw objects live in src/linux and reach the renderer only through d3d11_seam.h; the HD videos, the debug panel, the
 * subtitles and the game's text come to the screen as the host's overlay (linux_overlay.c), so the renderer's own hooks for
 * them have nothing to draw here. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "d3d11_seam.h"
#include "d3d_legacy.h"
#include "ddraw_compat.h"
#include "linux_d3d.h"
#include "linux_d3d11.h"

#define BACKEND (&jpt_d3d11_backend_ops)

unsigned long selfmod_entries(void) { return 0; }
double selfmod_total_ms(void) { return 0.0; }
void selfmod_report(double frames, double frame_ms) { (void)frames; (void)frame_ms; }
unsigned guest_profile_slots(void) { return 0; }
const char* guest_profile_slot_name(unsigned slot) { (void)slot; return ""; }
void guest_profile_snapshot(unsigned* out) { (void)out; }
int guest_profile_running(void) { return 0; }
int guest_profile_slot_physics(unsigned slot) { (void)slot; return 0; }
double guest_profile_sample_ms(void) { return 0.0; }
void guest_profile_window(void) {}

/* linux_screen.c commits the presentation and times the frames. */
void window_host_frame_commit(unsigned generation) { (void)generation; }
HWND window_host_surface(HWND window) { return window; }
void window_host_frame_presented(void) {}
void window_host_frame_presented_at_ns(int64_t done_ns) { (void)done_ns; }
void window_host_presentation_target(int ready) { (void)ready; }
void window_host_view_size(int* width, int* height) { lx_d3d11_window_size(width, height); }
int window_host_frames_allowed(void) { return 1; }

int d3dr_hardware(void) { return d3d11_seam_active(); }
void d3dr_device_lost(void) { BACKEND->device_lost(); }
void d3dr_frame_presented(double present_ms) { BACKEND->frame_presented(present_ms); }
void d3dr_frontend_release(void) { BACKEND->frontend_release(); }
HRESULT d3dr_clear(d3d_device_t* dev, DWORD count, const D3DRECT* rects, DWORD flags, D3DCOLOR color, float z) {
    return BACKEND->clear(dev, count, rects, flags, color, z);
}
/* Only linux_d3d11.c starts the renderer, after the renderer policy chose Direct3D 11. */
int renderer_backend_guard_d3d11(const char* caller) {
    (void)caller;
    return 1;
}

const char* ddraw_hresult_text(uint32_t hr, char* buf, size_t cap) {
    snprintf(buf, cap, "HRESULT 0x%08X", (unsigned)hr);
    return buf;
}
/* The renderer's surfaces are its own shadow objects: no guest COM pointer names one. */
dd_surface_t* dd_surface_from(void* iface) {
    (void)iface;
    return NULL;
}

void d3d_objects_counts(unsigned long* render_states, unsigned long* stage_states, unsigned long* failed_calls) {
    lx_d3d_stats_t st;
    lx_d3d_stats(&st);
    if (render_states) *render_states = (unsigned long)st.refused_states;
    if (stage_states) *stage_states = 0;
    if (failed_calls) *failed_calls = (unsigned long)st.unsupported_calls;
}
void d3d_objects_load_counts(unsigned long long* loads, unsigned long long* unchanged, unsigned long long* texels,
                             unsigned long long* changed_texels) {
    lx_d3d_stats_t st;
    lx_d3d_stats(&st);
    if (loads) *loads = st.texture_uploads + st.partial_uploads;
    if (unchanged) *unchanged = 0;
    if (texels) *texels = 0;
    if (changed_texels) *changed_texels = 0;
}

int game_text_boxes_known(void) { return 0; }

int video_hd_present(HWND window, const BYTE* bits, LONG pitch, const RECT* source, int rgb565, const uint16_t* gamma) {
    (void)window; (void)bits; (void)pitch; (void)source; (void)rgb565; (void)gamma;
    return 0;
}
const video_subtitle_image_t* video_subtitles_for_screen(int screen_w, int screen_h, int target_w, int target_h) {
    (void)screen_w; (void)screen_h; (void)target_w; (void)target_h;
    return NULL;
}
int video_test_visible(void) { return 0; }
void video_test_overlay(struct ID3D11Device* device, struct ID3D11DeviceContext* context, struct ID3D11RenderTargetView* target,
                        int width, int height) {
    (void)device; (void)context; (void)target; (void)width; (void)height;
}
void video_test_release(void) {}
int debug_menu_overlay_is_wanted(void) { return 0; }
void debug_menu_overlay(struct ID3D11Device* device, struct ID3D11DeviceContext* context, struct ID3D11RenderTargetView* target,
                        int width, int height) {
    (void)device; (void)context; (void)target; (void)width; (void)height;
}
void debug_menu_release(void) {}
