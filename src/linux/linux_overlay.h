/* The host's own drawing over the game's picture on Linux: the F6 frame counter (the same FPS text as the Windows title and panel,
 * the same measured rate) and the short notices of Quick Save and Quick Load, rasterised by linux_text into a copy of the frame the
 * presenter shows. The guest surface is never touched. */
#ifndef JPT_LINUX_OVERLAY_H
#define JPT_LINUX_OVERLAY_H

#include <stdint.h>

#include "linux_window.h"

void lx_overlay_reset(void);
void lx_overlay_configure(int frame_counter_on);
void lx_overlay_toggle_frame_counter(void);
int lx_overlay_frame_counter_on(void);
const char* lx_overlay_frame_counter_mode(void);
int lx_overlay_performance_on(void);
/* One frame was presented: the rate is measured over about a second of them. */
void lx_overlay_frame_presented(uint64_t now_ms);
/* The text of the counter ("FPS: 59.9"); 0 while it is off or no rate is measured yet. */
int lx_overlay_frame_counter_text(char* out, unsigned capacity);
/* The rate the title and the counter read; 0 until one is measured. */
int lx_overlay_fps(double* fps);
void lx_overlay_notice(const char* text, uint64_t now_ms);
/* The frame with the overlay drawn in (XRGB8888, an internal buffer valid until the next call); 0 when nothing shows. */
int lx_overlay_compose(const lx_frame_t* in, lx_frame_t* out, uint64_t now_ms);
/* The overlay alone at the presentation's own size, premultiplied RGBA of w x h (an internal buffer valid until the next call);
 * NULL when nothing shows. dpi_scale and scene as lx_panel_draw_layer's. */
const uint8_t* lx_overlay_layer(int w, int h, float dpi_scale, const float* scene, uint64_t now_ms);
/* The renderer draws the HUD, the menus and the counter itself (lx_overlay_draw_panel): lx_overlay_layer then holds the
 * notices only. */
void lx_overlay_set_gpu_panel(int on);
/* The last lx_overlay_layer left the panel to the renderer. */
int lx_overlay_panel_due(void);
/* That panel as draw lists for a GPU renderer at the layer's size (lx_panel_build_gpu); 0 when nothing is due. */
struct dmp_gpu_draw_s;
int lx_overlay_build_panel_gpu(struct dmp_gpu_draw_s* out, int width, int height);
#ifdef _WIN32
/* Draws it on the Direct3D 11 device into target (width x height, the layer's size), as lx_panel_draw_d3d11. */
int lx_overlay_draw_panel_d3d11(void* device, void* context, void* target, int width, int height);
#endif

#endif
