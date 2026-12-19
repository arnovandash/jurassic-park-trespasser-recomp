/* The Direct3D 11 renderer (d3d11_renderer.c) as the 64-bit host's GPU (lx_gpu_ops_t, linux_d3d.h). The host keeps the guest's
 * objects, the CPU copy and its coherence; everything handed over here is host memory: vertices in render target pixels,
 * prepared BGRA8888 textures, and boxes, overlays and readbacks in the guest screen's pixels. */
#ifndef TRESPASSER_D3D11_SEAM_H
#define TRESPASSER_D3D11_SEAM_H

#include <windows.h>
#include <stddef.h>
#include <stdint.h>

#include "jpt_render_seam.h"
#include "renderer_backend.h"
#include "video_gpu.h"

#ifdef __cplusplus
extern "C" {
#endif

int d3d11_seam_start(const jpt_win_renderer_cfg_t* cfg);
void d3d11_seam_stop(void);
int d3d11_seam_active(void);
/* The render box of the window the target lives in; 0 x 0 follows the window's view size. */
void d3d11_seam_set_render_box(unsigned width, unsigned height);

int d3d11_seam_begin(uint32_t legacy_w, uint32_t legacy_h);
void d3d11_seam_target_size(uint32_t* w, uint32_t* h);
int d3d11_seam_uses_mips(void);
uint64_t d3d11_seam_texture_create(const jpt_render_tex_desc_t* desc, const void* pixels);
int d3d11_seam_texture_update(uint64_t id, const jpt_render_tex_desc_t* desc, const void* pixels, const jpt_render_rect_t* dirty);
int d3d11_seam_texture_alive(uint64_t id);
void d3d11_seam_texture_destroy(uint64_t id);
void d3d11_seam_scissor(int enabled, int32_t x, int32_t y, uint32_t w, uint32_t h);
int d3d11_seam_draw(const jpt_render_state_t* state, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                    const uint16_t* indices, uint32_t index_count);
/* The guest's own vertices (fvf, legacy pixels), translated once into the batch as the x86 renderer does. */
/* Draws whose state is shaded take vertices with vertex_shade.h words; materials below count never change. */
int d3d11_seam_shade_ready(void);
void d3d11_seam_shade_materials(const uint32_t (*materials)[4], uint32_t count);
/* 1024 entries and 4 constants (vertex_shade_fog_params_t) a table; tables below count never change. */
void d3d11_seam_shade_fog(const float* tables, const float* params, uint32_t count);
int d3d11_seam_draw_guest(const jpt_render_state_t* state, int prim, uint32_t fvf, const void* vertices, uint32_t count,
                          const uint16_t* indices, uint32_t index_count);
/* The terrain mesh in immutable buffers, and one range of it drawn with the state's texture and the shade fog tables. */
int d3d11_seam_terrain_mesh(const jpt_terrain_mesh_t* mesh);
int d3d11_seam_terrain_draw(const jpt_render_state_t* state, const jpt_terrain_draw_t* draw);
/* A run of instances of the static mesh store (lx_gpu_ops_t.mesh_draw), in buffers kept until the store's serial changes. */
int d3d11_seam_mesh_draw(const jpt_render_state_t* state, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw);
void d3d11_seam_clear(int color, uint32_t argb, int depth, float z);
void d3d11_seam_select_waves(uint32_t slot);
/* waves: the slot's wave field (two floats a texel), NULL when it did not change. */
void d3d11_seam_water_params(const float* waves, uint32_t w, uint32_t h);
void d3d11_seam_sky_params(const float sky[5]);
/* The camera's tan(half height) comes from widescreen_view_tan_half_height, as on the 32-bit host. */
void d3d11_seam_ao_params(int level, int gameplay);
int d3d11_seam_read_scene(const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h, uint16_t* out, size_t pitch_pixels);
int d3d11_seam_read_last(uint16_t* out, uint32_t w, uint32_t h, size_t pitch_pixels);
int d3d11_seam_overlay(const uint32_t* bgra, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w,
                       uint32_t legacy_h, int opaque);
/* Software polygon pixels tested against the scene's depth (lx_gpu_ops_t.overlay_depth). */
int d3d11_seam_overlay_depth(const uint32_t* packed, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w,
                             uint32_t legacy_h);
unsigned d3d11_seam_generation(void);
/* A software polygon the GPU draws in place of its spans (lx_gpu_ops_t.texture_polygon_prepare, texture_polygon). */
gpu_polygon_status_t d3d11_seam_texture_polygon_prepare(const gpu_texture_polygon_t* p);
int d3d11_seam_texture_polygon(const gpu_texture_polygon_t* p);

typedef struct {
    HWND window;
    uint32_t width, height; /* the window's pixels */
    float view[4];          /* where the picture lands: left, top, right, bottom as fractions of the window */
    const uint8_t* overlay; /* premultiplied RGBA over the whole window, NULL for none */
    int overlay_w, overlay_h;
    int vsync;
    /* The HUD and menus drawn on the device (ID3D11Device, ID3D11DeviceContext, ID3D11RenderTargetView) into a target of the
     * view's size cleared to transparent, under the overlay; NULL for none. 1 when it drew. */
    int (*draw_panel)(void* device, void* context, void* target, int width, int height);
    /* The HD loading screen over the picture, as the 32-bit renderers' set_frontend: premultiplied BGRA filling the view, with
     * the rectangle changed since the last frame that had it (left, top, right, bottom; empty for none). */
    const uint32_t* frontend;
    int frontend_w, frontend_h, frontend_dirty[4];
} d3d11_seam_present_t;

/* The guest's gamma ramp (DDGAMMARAMP: 256 red, green and blue), applied to the scene and to CPU pictures as on x86. */
void d3d11_seam_set_gamma(const uint16_t* ramp);
/* The frame's 3D scene, with ambient occlusion, water and the geometry bridge as the x86 host presents them. */
int d3d11_seam_present_scene(const d3d11_seam_present_t* p);
/* A picture the CPU made (menus, videos, loading): RGB565 or XRGB8888. */
int d3d11_seam_present_picture(const d3d11_seam_present_t* p, const void* pixels, int w, int h, int pitch, int rgb565);

typedef struct {
    const uint32_t* pixels; /* premultiplied BGRA, w x h */
    int x, y, w, h;         /* on the window */
    unsigned generation;    /* changes with the pixels */
} d3d11_seam_subtitle_t;
/* A frame of a Smacker video over the whole window (layout on it), f NULL for black, with its subtitle; the guest's gamma
 * applies. */
int d3d11_seam_present_video(const d3d11_seam_present_t* p, const video_gpu_frame_t* f, const vl_layout_t* layout,
                             const d3d11_seam_subtitle_t* subtitle);

#ifdef __cplusplus
}
#endif

#endif
