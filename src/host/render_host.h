/* What the Direct3D 11 renderer (src/host/ddraw/d3d11_*.c) asks of the host it runs in. The x86 host defines these in its
 * own modules (host.h includes this header); the 64-bit host defines them in src/linux/linux_render_host.c. */
#ifndef TRESPASSER_RENDER_HOST_H
#define TRESPASSER_RENDER_HOST_H

#include <windows.h>
#include <stdint.h>

#include "engine_mode.h"
#include "gpu_polygon.h"
#include "guest_abi.h"
#include "guest_features.h"

#ifdef __cplusplus
extern "C" {
#endif

unsigned long selfmod_entries(void);
double selfmod_total_ms(void);
#define GUEST_PROFILE_MAX_SLOTS 64
unsigned guest_profile_slots(void);
const char* guest_profile_slot_name(unsigned slot);
void guest_profile_snapshot(unsigned* out);
int guest_profile_running(void);
/* The slots of the physics code's stages, and the time one sample stands for. */
int guest_profile_slot_physics(unsigned slot);
double guest_profile_sample_ms(void);
void guest_profile_window(void);
void selfmod_report(double frames, double frame_ms);

void window_host_frame_commit(unsigned generation);
HWND window_host_surface(HWND window);
void window_host_frame_presented(void);
/* The same for a frame a render thread presented, at that time (jpt_rq_now_ns). */
void window_host_frame_presented_at_ns(int64_t done_ns);
/* A swap chain was made for the presentation surface (1) or released (0). */
void window_host_presentation_target(int ready);
void window_host_view_size(int* width, int* height);
/* Presentation stops once the host is closing the game; the game's frames still run. */
int window_host_frames_allowed(void);

void d3dr_frontend_release(void);
const char* ddraw_hresult_text(uint32_t hr, char* buf, size_t cap);

int game_text_drawing(void);
/* The overlay's TextOutA calls reach shim_TextOutA, so each string's box is known before it is drawn. */
int game_text_boxes_known(void);
/* Inside a RasterBlt from another raster onto the game's screen. */
int ui_screen_blt_writes_only(void);
/* A present now would show a blank screen between two menu frames (ui_present_held): the last frame stays up. */
int ui_canvas_present_held(void);

/* An HD video is playing: its frames are drawn with the immediate context. */
int video_hd_playing(void);
/* A present of the game's screen; 1 when the video surface showed it. gamma: DDGAMMARAMP. */
int video_hd_present(HWND window, const BYTE* bits, LONG pitch, const RECT* source, int rgb565, const uint16_t* gamma);
/* After each Present of the game's own surface. */
void video_hd_main_presented(void);
void video_hd_release(void);

typedef struct {
    const uint32_t* pixels; /* premultiplied BGRA, w x h */
    int x, y, w, h;         /* on the target */
    unsigned generation;    /* changes with the pixels */
} video_subtitle_image_t;
/* The subtitle on the game's screen as presented (screen_w x screen_h scaled to target_w x target_h); NULL for none. */
const video_subtitle_image_t* video_subtitles_for_screen(int screen_w, int screen_h, int target_w, int target_h);

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
/* Hardware renderer: the image drawn over a render target. */
void d3dr_draw_video_subtitle(struct ID3D11RenderTargetView* target, int width, int height,
                              const video_subtitle_image_t* image);
int video_test_visible(void);
/* Before each Present of the game's own surface: the panel over its back buffer. */
void video_test_overlay(struct ID3D11Device* device, struct ID3D11DeviceContext* context,
                        struct ID3D11RenderTargetView* target, int width, int height);
void video_test_release(void);
int debug_menu_overlay_is_wanted(void);
void debug_menu_overlay(struct ID3D11Device* device, struct ID3D11DeviceContext* context,
                        struct ID3D11RenderTargetView* target, int width, int height);
void debug_menu_release(void);

#ifdef __cplusplus
}
#endif

#endif
