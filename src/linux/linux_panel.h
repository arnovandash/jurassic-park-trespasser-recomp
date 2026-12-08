/* The host's menus and HUD on Linux: the F3 Objectives window, the F10 Cheats panel, the compass, the objective markers and the
 * minimap, drawn by the same Dear ImGui code the Windows host draws with (src/host/debug_menu_panel.cpp) through a software backend
 * into a copy of the game's frame. The model, the layout and the hit table are shared; only the pixels are Linux's. */
#ifndef JPT_LINUX_PANEL_H
#define JPT_LINUX_PANEL_H

#include <stdint.h>

#include "debug_menu_layout.h"

/* Something of the host is to be drawn over the frame: a menu, the HUD or the frame counter. */
int lx_panel_wanted(int frame_counter_on);
/* Draws it into pixels (XRGB8888, width x height, pitch in pixels); counter is the frame counter's text or NULL. 1 when anything
 * was drawn. */
int lx_panel_draw(uint32_t* pixels, int width, int height, int pitch, const char* counter);
/* Draws it at the presentation's own size into straight-alpha RGBA (width x height x 4, cleared by the caller), dpi_scale as
 * the display's, under the game's text of the frame (text_layer.h). scene: x, y, w, h of the 3D view as fractions; NULL for
 * the whole layer. 1 when anything was drawn. */
int lx_panel_draw_layer(uint8_t* rgba, int width, int height, float dpi_scale, const float* scene, const char* counter);
/* The same as Dear ImGui's draw lists for a GPU renderer (debug_menu_panel.h dmp_build_gpu, valid until the next call): 1
 * drawn, 0 nothing to show. */
struct dmp_gpu_draw_s;
int lx_panel_build_gpu(struct dmp_gpu_draw_s* out, int width, int height, float dpi_scale, const float* scene,
                       const char* counter);
#ifdef _WIN32
/* The same on the Direct3D 11 device (ID3D11Device, ID3D11DeviceContext, ID3D11RenderTargetView of width x height). */
int lx_panel_draw_d3d11(void* device, void* context, void* target, int width, int height, float dpi_scale, const float* scene,
                        const char* counter);
#endif
/* Where the drawn menu can be clicked. */
const dml_hits_t* lx_panel_hits(void);
void lx_panel_release(void);

#endif
