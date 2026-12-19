/* Direct3D 6 for the guest on Linux: IDirect3D3 (a face of the DirectDraw object), IDirect3DDevice3, IDirect3DViewport3 and
 * IDirect3DTexture2 (a face of the texture surface), with the vtables of Microsoft's d3d.h. linux_d3d.c holds the objects and the
 * state, linux_d3d_target.c draws with it through the GPU operations below (src/vulkan in the game, a recorder in the tests). */
#ifndef JPT_LINUX_D3D_H
#define JPT_LINUX_D3D_H

#include <stddef.h>
#include <stdint.h>

#include "gpu_polygon.h"
#include "guest_thunks.h"
#include "host_policy.h"
#include "jpt_config.h"
#include "jpt_render_seam.h"

#define LX_GPU_WAVE_SLOTS 4u

typedef struct {
    const char* name;
    /* The renderer can draw this run; asked before the window exists. */
    int (*available)(void);
    /* Sizes the target for a legacy_w x legacy_h picture and opens the frame when none is open; 0 when nothing can be drawn. */
    int (*begin)(uint32_t legacy_w, uint32_t legacy_h);
    void (*target_size)(uint32_t* w, uint32_t* h);
    int (*uses_mips)(void);
    uint64_t (*texture_create)(const jpt_render_tex_desc_t* desc, const void* pixels);
    int (*texture_update)(uint64_t id, const jpt_render_tex_desc_t* desc, const void* pixels, const jpt_render_rect_t* dirty);
    int (*texture_alive)(uint64_t id);
    void (*texture_destroy)(uint64_t id);
    void (*scissor)(int enabled, int32_t x, int32_t y, uint32_t w, uint32_t h);
    int (*draw)(const jpt_render_state_t* state, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                const uint16_t* indices, uint32_t index_count);
    void (*clear)(int color, uint32_t argb, int depth, float z);
    void (*select_waves)(uint32_t slot);
    void (*water_params)(float strength, float rhw_metre, const float bounds[4], const float* waves, uint32_t w, uint32_t h);
    void (*sky_params)(const float sky[5]);
    void (*ao_params)(int level, float tan_half_height, int gameplay);
    /* The scene so far, in legacy pixels. */
    int (*read_scene)(const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h, uint16_t* out, size_t pitch_pixels);
    /* The last scene presented. */
    int (*read_last)(uint16_t* out, uint32_t w, uint32_t h, size_t pitch_pixels);
    int (*overlay)(const uint32_t* bgra, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h,
                   int opaque);
    /* Changes when the renderer, its textures and its target were lost. */
    unsigned (*generation)(void);
    /* A software polygon drawn in place of its spans (gpu_polygons.c), in legacy pixels with origin_bytes 0: prepare
     * uploads its texels and tables before the spans would run, draw draws it once its planes are known. */
    gpu_polygon_status_t (*texture_polygon_prepare)(const gpu_texture_polygon_t* p);
    int (*texture_polygon)(const gpu_texture_polygon_t* p);
    /* Optional: the video memory the driver lets the process use and what it uses; 0 when it cannot tell. */
    int (*memory)(uint64_t* budget, uint64_t* usage);
    /* Optional: draw takes the guest's own vertices (fvf, legacy pixels) as they are, with no copy before its own. */
    int (*draw_guest)(const jpt_render_state_t* state, int prim, uint32_t fvf, const void* vertices, uint32_t count,
                      const uint16_t* indices, uint32_t index_count);
    /* Optional, without draw_guest: the guest's D3DTLVERTEX vertices in place, scaled to the target while draw copies them. */
    int (*draw_tl)(const jpt_render_state_t* state, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                   const uint16_t* indices, uint32_t index_count, float scale_x, float scale_y);
    /* Optional pair: vertex shaders that compute shaded vertices (vertex_shade.h) from a table of material colours. */
    int (*shade_ready)(void);
    void (*shade_materials)(const uint32_t (*materials)[4], uint32_t count);
    /* vertex_shade.h fog tables: 1024 entries and 4 constants each; tables below count never change. */
    void (*shade_fog)(const float* tables, const float* params, uint32_t count);
    /* Optional pair: the terrain mesh kept in GPU buffers until another serial replaces it, and one range of it drawn
     * with the state's texture and the fog tables given to shade_fog. */
    int (*terrain_mesh)(const jpt_terrain_mesh_t* mesh);
    int (*terrain_draw)(const jpt_render_state_t* state, const jpt_terrain_draw_t* draw);
    /* Optional: a range of the static mesh store drawn for a run of instances (mesh_draw.c), with the state's texture. */
    int (*mesh_draw)(const jpt_render_state_t* state, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw);
    /* Optional: a box of software polygon pixels (tsync_depth_pack), each drawn only where the scene's depth is not nearer
     * than its own; no depth is written. A renderer with it honours gpu_texture_polygon_t.depth_test too. */
    int (*overlay_depth)(const uint32_t* packed, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w,
                         uint32_t legacy_h);
} lx_gpu_ops_t;

void lx_d3d_set_gpu(const lx_gpu_ops_t* ops);
/* Records DrawPrimitive calls and replays them together while the renderer takes guest vertices (draw_guest or draw_tl);
 * the renderer is looked at on every draw, so it may be chosen, lost or replaced after this. Off by default. */
void lx_d3d_set_draw_batching(int on);
/* Groups recorded before a part of the batch goes to the replay thread. */
void lx_d3d_set_replay_chunk(unsigned groups);

typedef enum {
    LX_BATCH_REFUSE_INDEXED, LX_BATCH_REFUSE_RENDERER, LX_BATCH_REFUSE_PRIMITIVE, LX_BATCH_REFUSE_SIZE, LX_BATCH_REFUSE_SKY,
    LX_BATCH_REFUSE_SCENE, LX_BATCH_REFUSE_FORMAT, LX_BATCH_REFUSE_MEMORY, LX_BATCH_REFUSE_TARGET, LX_BATCH_REFUSE_OVERRIDE,
    LX_BATCH_REFUSE_WATER, LX_BATCH_REFUSE_TEXTURE, LX_BATCH_REFUSES
} lx_batch_refusal_t;
typedef enum {
    LX_BATCH_FLUSH_IMPORT, LX_BATCH_FLUSH_RELEASE, LX_BATCH_FLUSH_DIRECT, LX_BATCH_FLUSH_FULL, LX_BATCH_FLUSH_DEVICE,
    LX_BATCH_FLUSH_SCENE, LX_BATCH_FLUSH_CLEAR, LX_BATCH_FLUSH_FRAME, LX_BATCH_FLUSH_CPU, LX_BATCH_FLUSH_TEXTURE,
    LX_BATCH_FLUSH_UPLOAD, LX_BATCH_FLUSH_RENDERER, LX_BATCH_FLUSH_TEST, LX_BATCH_FLUSHES
} lx_batch_flush_t;
#define LX_BATCH_TOP_IMPORTS 6
/* Session totals of the early batching (target layer, before the renderer); lx_d3d_reset does not clear them. eligible: draws
 * offered to the recorder (batching on, no index list, a renderer that takes guest vertices). */
typedef struct {
    int requested, active;
    unsigned long long draws, eligible, recorded, replayed, groups, largest_group, refused[LX_BATCH_REFUSES], flushes[LX_BATCH_FLUSHES];
    /* scenes_joined: BeginScene with draws of the scenes before still recorded; buffer_bytes: the buffers' size now. */
    unsigned long long scenes_joined, buffer_growths, buffer_bytes;
    /* The replay thread: groups it drew, the parts handed to it, and why a part or a whole flush stayed on the guest's thread. */
    unsigned long long worker_groups, handoffs, handoff_busy, handoff_stale, flushes_serial;
    unsigned top_imports;
    uint32_t top_import_va[LX_BATCH_TOP_IMPORTS];
    unsigned long long top_import_flushes[LX_BATCH_TOP_IMPORTS];
} lx_batch_stats_t;
void lx_d3d_batch_stats(lx_batch_stats_t* out);
const char* lx_batch_refusal_name(lx_batch_refusal_t why);
const char* lx_batch_flush_name(lx_batch_flush_t why);
/* For the boot log: whether recording is on and why. */
const char* lx_d3d_draw_batching_state(void);
const lx_gpu_ops_t* lx_d3d_gpu(void);
/* Optional: asked before each DrawPrimitive; a draw it answers nonzero for was already made another way. */
void lx_d3d_set_draw_skip(int (*skip)(uint32_t type, uint32_t fvf, uint32_t vertices_va, uint32_t count));
/* A range of the terrain mesh drawn through the guest device IDirect3DDevice3 `device`; 0 when it was not drawn. */
int lx_d3d_draw_terrain(uint32_t device, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw);
/* A run of static mesh instances drawn through the guest device `device` with its current states; with draw NULL,
 * whether the renderer can draw them. 0 when nothing was drawn. */
int lx_d3d_draw_meshes(uint32_t device, const jpt_mesh_gpu_store_t* store, jpt_mesh_gpu_draw_t* draw);
/* Around what is drawn before the depth sort: a depth-writing alpha-tested draw does not blend, so a filtered edge
 * holds no colour of what was drawn before it in place of what is drawn behind it later. */
void lx_d3d_early_cutout(int on);
/* Optional: called after the guest made an IDirect3DDevice3 (also when the game restores Direct3D after Alt+Tab). */
extern void (*lx_d3d_device_created)(void);
/* Optional: the picture SetTexture binds in place of the guest's `picture` (mesh_draw_finest_picture). */
extern uint32_t (*lx_d3d_texture_picture)(uint32_t picture);
/* Whether the DirectDraw surface `surface` is the render target of the guest device `device` inside a scene. */
int lx_d3d_scene_surface(uint32_t device, uint32_t surface);
/* Direct3D is offered to the guest. */
int lx_d3d_hardware(void);
/* Whether the renderer draws the game's meshes from its own buffers. */
int lx_d3d_draws_meshes(void);
void lx_d3d_reset(void);

typedef enum { LX_D3D_DIRECT3D3, LX_D3D_DEVICE3, LX_D3D_VIEWPORT3, LX_D3D_TEXTURE2, LX_D3D_INTERFACES } lx_d3d_interface_t;
typedef struct {
    const char* name;
    ht_fn_t fn; /* NULL: refused with DDERR_UNSUPPORTED */
    int argc;   /* with `this`: the dwords the method pops */
} lx_d3d_method_t;
const lx_d3d_method_t* lx_d3d_methods(lx_d3d_interface_t which, unsigned* count);
/* The interface's vtable in guest memory. */
uint32_t lx_d3d_vtable(lx_d3d_interface_t which);

typedef struct {
    unsigned devices, viewports;
    unsigned long long draws, skipped_draws, clears, refused_states, unsupported_calls, water_draws, wave_uploads, sky_draws,
        texture_uploads, partial_uploads, dynamic_textures, readbacks, composites, uploads, gpu_frames, cpu_frames, cpu_polygons,
        gpu_polygons, guest_vertex_draws, parked_textures, adopted_textures, batched_draws, batch_groups, batch_flushes;
} lx_d3d_stats_t;
void lx_d3d_stats(lx_d3d_stats_t* out);
void lx_d3d_log_summary(void);

/* One draw in LX_DRAW_CHAIN_SAMPLE is timed through the host's DrawPrimitive code (deep telemetry only): the stage totals are
 * sums of the sampled draws (the log divides by the number sampled). */
#define LX_DRAW_CHAIN_SAMPLE 8u
typedef struct {
    unsigned long long draws, sampled;
    double validate_ms, prepare_ms, submit_ms;
} lx_draw_chain_t;
void lx_target_draw_chain(lx_draw_chain_t* out);

/* What the DirectDraw surfaces tell the target and the textures. Slots are linux_ddraw.c's. */
void lx_d3d_cpu_access(int slot, cpu_access_t access);
/* rect: left, top, right, bottom; NULL for the whole surface. */
void lx_d3d_cpu_written(int slot, const int32_t* rect);
/* Unlock: 1 when the Lock was one that touches no pixel. */
int lx_d3d_unlocked(int slot);
/* GDI is about to draw into the surface whose pixels start at bits, inside box (left, top, right, bottom; NULL: anywhere).
 * Under the text overlay's DC the target captures only those tiles. */
void lx_d3d_text_box(const uint8_t* bits, const int32_t* box);
/* A colour fill of a render target; 0 when the caller fills the pixels. */
int lx_d3d_fill(int slot, const int32_t rect[4], uint32_t color);
void lx_d3d_surface_freed(int slot);
/* A custom level's picture stands for the texture until it is written again; 0: none does. */
void lx_d3d_texture_override(uint32_t iface, int id);
/* Before the buffers of the chain are exchanged: 1 when the GPU's scene is the picture. The CPU copy is complete otherwise. */
int lx_d3d_flip(const int* chain, unsigned count);
void lx_d3d_flipped(int front, const int* chain, unsigned count);
/* Around the game's WM_PAINT handler: it draws a whole scene and never presents it, and the game clears only after a
 * Flip, so the next frame would be drawn over that scene and its depth. When anything was drawn since begin (the value
 * it returned), end repeats the frame's clear; 1 when it did. */
unsigned long long lx_d3d_paint_begin(void);
int lx_d3d_paint_end(unsigned long long draws);

/* The launcher's effects. */
void lx_d3d_configure_effects(int water_refraction, int enhanced_sky, int ao_level);
int lx_d3d_water_enabled(void);
void lx_d3d_sky_begin(const float sky[5]);
void lx_d3d_sky_end(void);
/* The next draw is the layers of the custom sky instead. */
void lx_d3d_sky_layers(int on);
void lx_d3d_sky_free(void* gpu);
/* A row of a water texture was written: the main screen Lock that follows it touches no pixel. */
void lx_d3d_water_row(void);
/* Called at BeginScene; gives the level's fog colour, 0 when there is none. */
void lx_d3d_set_fog_sync(int (*sync)(uint32_t* color));
/* Whether the scene may be shown without the CPU picture (no menu or loading layer over it), and the camera's tan(half height). */
void lx_d3d_set_view(int (*scene_shown)(void), float (*tan_half_height)(void));
/* x, y, w, h of the frame's 3D view as fractions of the target; 0 before one was drawn. */
int lx_d3d_scene_view(float out[4]);
/* The guest function that locks the screen, for target_access_reads. */
void lx_d3d_set_lock_caller(uint32_t (*caller)(void));
/* Whether the game is drawing its text overlay (aliased glyphs, opaque prompts): a GetDC then only writes. */
void lx_d3d_set_text_drawing(int (*drawing)(void));
/* Whether the screen blit in progress only overwrites the screen (NULL: unknown, so it reads). */
void lx_d3d_set_blt_writes_only(int (*writes_only)(void));

/* A polygon the game rasterises itself: box in its raster's pixels, the raster's offset in the surface in bytes, and whether it reads
 * what is under it. The Lock that follows is limited to the box. */
#define LX_POLYGON_VERTICES 16u
typedef struct {
    unsigned count;
    float x[LX_POLYGON_VERTICES], y[LX_POLYGON_VERTICES], depth[LX_POLYGON_VERTICES]; /* the raster's pixels; gpu_polygons_vertex_depth */
} lx_polygon_shape_t;
/* shape: what tests its pixels against the scene's depth (lx_d3d_polygon_depth); NULL: they are drawn over everything. */
void lx_d3d_cpu_polygon(uint32_t surface_iface, const long box[4], uint32_t origin_bytes, int reads, const lx_polygon_shape_t* shape);
/* Whether the renderer tests software polygons against the scene's depth. */
int lx_d3d_polygon_depth(void);
void lx_d3d_cpu_polygon_done(void);
/* A software polygon the GPU draws instead (gpu_polygons.c), as d3dr_texture_polygon_prepare and d3dr_texture_polygon:
 * prepare orders it against the CPU polygons of the surface before its spans would run. */
gpu_polygon_status_t lx_d3d_texture_polygon_prepare(uint32_t surface_iface, const gpu_texture_polygon_t* p);
int lx_d3d_texture_polygon(uint32_t surface_iface, const gpu_texture_polygon_t* p);

/* linux_d3d_guest.c: the guest hooks behind the effects and the software polygons (sky, water rows, DrawPolygon). */
void lx_d3d_guest_install(const jpt_config_t* cfg);
/* GetTickCount's answer: inside a texture upload window, the window's clock. */
uint32_t lx_d3d_upload_tick(uint32_t now);
void lx_d3d_guest_remove(void);

#endif
