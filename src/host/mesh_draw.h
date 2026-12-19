#ifndef JPT_MESH_DRAW_H
#define JPT_MESH_DRAW_H

#include <stdint.h>

#include "guest_va.h"
#include "jpt_mesh.h"
#include "jpt_render_seam.h"

/* Static and movable main-scene meshes drawn by the host in place of the game's per-polygon pipeline (CRenderShape, projection,
 * occlusion pass, depth sort and bDrawPolygonD3D): an instance whose polygons facing the camera all carry the lighting
 * the game computed for them is projected here and queued; the queue is drawn before the occlusion pass, as triangle
 * lists through the game's Direct3D device, with its render state cache (CDirect3DRenderState) kept in step. */

#define MESH_DRAW_RENDERER GVA(0x00738290) /* srd3dRenderer: its first word is the lock mode, 1 for hardware */
#define MESH_DRAW_SET_MODE GVA(0x00555B00) /* CScreenRenderAuxD3D::SetD3DModePriv, thiscall with the mode */

typedef enum {
    MESH_DRAW_QUEUED,
    MESH_DRAW_OFF,
    MESH_DRAW_FIRST,    /* the game has added no mesh polygon to this frame's list yet: with none it never reaches the flush */
    MESH_DRAW_REFRESH,  /* the game draws it first, and again after the device was restored */
    MESH_DRAW_UNLIT,    /* a polygon facing the camera has no captured lighting yet */
    MESH_DRAW_CAMERA,
    MESH_DRAW_TEXTURE,  /* a texture without a Direct3D picture the host can bind */
    MESH_DRAW_DEPTH,    /* every point nearer than the near plane */
    MESH_DRAW_MEMORY,
    MESH_DRAW_OVERLAP,  /* a software polygon behind it would paint over it: the depth sort orders those */
    MESH_DRAW_TURNING,  /* it turns to face the camera or moved, and its light could not be computed again for this frame */
    MESH_DRAW_FINER,    /* the texture level the game would draw a visible polygon from is not on the card: the game draws it, loading it */
    MESH_DRAW_OUTCOMES
} mesh_draw_outcome_t;

typedef struct {
    unsigned long long offers, outcomes[MESH_DRAW_OUTCOMES], outcome_polygons[MESH_DRAW_OUTCOMES];
    unsigned long long polygons, triangles, batches, frames, evicted, undrawn, no_scene, late_overlaps;
    unsigned long long gpu_instances, gpu_draws, gpu_refused, store_vertices, host_lit, host_relit, host_moved, late_drawn, late_at_end, overlap_kept;
    unsigned long long queues_followed; /* queues kept across a move of the lightings table */
    unsigned long long queues_unflushed; /* queues the next frame found never drawn */
    unsigned long long pictures_finer;   /* game binds of a mesh texture's level moved to a finer level on the card */
    double offer_ms, draw_ms;
} mesh_draw_stats_t;

/* With the hardware renderer and the occlusion pass's hook in place; 0 turns it off. */
void mesh_draw_install(int on);
int mesh_draw_enabled(void);

/* `context` is the CRenderContext, `shape` the CRenderShape's presences, object_to_camera the instance's transform, pose
 * its world presence (NULL: unknown, never lit again for a move) and frame the game's frame counter. */
mesh_draw_outcome_t mesh_draw_offer(const jpt_mesh_t* mesh, jpt_mesh_lighting_t* lighting, uint32_t context, uint32_t shape,
                                    const float object_to_camera[12], const float* pose, unsigned world, uint32_t frame);
/* CMesh::Render in the game added polygons to the frame's list: the queue opens, as its flush is now sure to come. */
void mesh_draw_game_drew(unsigned world, uint32_t frame);
/* Lights an instance with the game's own lighting, in the light context of `context` set for `shape`: with `again`
 * every lit polygon once more (jpt_mesh_lighting_relight), 1 when done; otherwise what the game has not lit
 * (jpt_mesh_lighting_compute), returning the polygons lit. */
typedef uint32_t (*mesh_draw_light_t)(uint32_t context, uint32_t shape, const jpt_mesh_t* mesh, jpt_mesh_lighting_t* lighting,
                                      int again);
void mesh_draw_set_lighter(mesh_draw_light_t light);

/* What a lighter calls in the game: CRenderShape's lighting setup (0x0051B5B7) and the light list. */
#define MESH_LIGHTS_SET_CONTEXT GVA(0x00538FD0) /* CLightList::SetViewingContext, thiscall (world, camera) */
#define MESH_LIGHTS_GET GVA(0x00539190)         /* CLightList::cvGetLighting, thiscall (point, normal, clut) -> st(0) */
#define MESH_SHAPE_WORLD GVA(0x0051BFE0)        /* thiscall on the render shape */
#define MESH_PRESENCE_COMPOSE GVA(0x00479890)   /* cdecl (result, presence, presence) */
#define MESH_PRESENCE_CAMERA GVA(0x004CE2E0)    /* thiscall (result) */
/* The decoded meshes or lightings the queue points into are about to be freed. */
void mesh_draw_invalidate(void);
/* The lightings table moved its records: the queue follows them, and is dropped only when a record it holds was freed. */
void mesh_draw_lightings_moved(const jpt_mesh_lightings_t* table);
/* The decoded meshes are about to be freed: the GPU store, laid out from them, starts over too. */
void mesh_draw_meshes_freed(void);
/* The game made its Direct3D device again (CDirect3D::Restore after Alt+Tab): its textures come back as the game draws
 * with them, so every mesh goes to the game until the game has drawn it once since. */
void mesh_draw_device_restored(void);
/* Whether the game last drew a mesh at game_frame before the restore seen at frame restored_at. */
int mesh_draw_before_restore(uint32_t game_frame, uint32_t restored_at);

/* Draws one range of the store for a run of instances through the game's device, with its current state; draw NULL asks
 * whether the renderer can. 0 leaves those instances to the transformed vertices. */
typedef int (*mesh_draw_gpu_t)(uint32_t device, const jpt_mesh_gpu_store_t* store, jpt_mesh_gpu_draw_t* draw);
void mesh_draw_set_gpu(mesh_draw_gpu_t gpu);
/* Around what is drawn before the depth sort (host meshes, early transparent polygons): a transparent texel shows and
 * writes depth only from half alpha, so a soft edge cannot hide what the sort draws behind it later. */
void mesh_draw_early_phase(int on);
/* Turns off blending for depth-writing alpha-tested draws (lx_d3d_early_cutout); called with the early phase and around
 * the late instances, which draw out of the depth sort's order as well. */
void mesh_draw_set_cutout(void (*cutout)(int on));
/* For the game's own bind of the Direct3D picture `picture`: the picture of the finest level of the same mesh texture the
 * card holds, so the game's draws and the host's show one level; `picture` when there is none. */
uint32_t mesh_draw_finest_picture(uint32_t picture);
/* The ALPHAFUNC and ALPHAREF the early phase uses in place of the device's. */
void mesh_draw_cutout_state(uint32_t func, uint32_t ref, uint32_t* out_func, uint32_t* out_ref);
/* The store's vertex for each corner of the mesh, at out[corner], and an instance's rows: camera = rows * (x, y, z, 1). */
void mesh_draw_gpu_corners(const jpt_mesh_t* mesh, jpt_mesh_gpu_vertex_t* out);
void mesh_draw_gpu_rows(const float object_to_camera[12], float rows[3][4]);
/* Before the occlusion pass, with its render polygon array {count, first}: draws the frame's queue, but for the instances
 * the list's software polygons lie wholly behind, which wait for them when mesh_draw_set_late is on. */
void mesh_draw_flush(uint32_t list, uint32_t frame, unsigned world);
/* The depth sort drew `polygon` (CScreenRender::DrawPolygon): a late instance waiting for no other is drawn after it. */
void mesh_draw_polygon_drawn(uint32_t polygon);
/* CScreenRender::DrawPolygons returned: every late instance still waiting is drawn. */
void mesh_draw_list_drawn(void);
/* On only with both hooks above in place. */
void mesh_draw_set_late(int on);
/* Asked for each list: whether software polygons are tested against the scene's depth. Then none paints over a nearer mesh
 * and every mesh is drawn before the sort. NULL, as at the start: they are not. */
void mesh_draw_set_depth_tested(int (*tested)(void));
#define MESH_DRAW_SCREEN_VTABLE GVA(0x0064E760) /* CScreenRenderDWIT<uint16>: DrawPolygons in slot 8, DrawPolygon in 10 */
#define MESH_DRAW_DRAW_POLYGONS_SLOT 0x20u

const char* mesh_draw_outcome_name(mesh_draw_outcome_t outcome);
void mesh_draw_stats(mesh_draw_stats_t* out);
void mesh_draw_reset_stats(void);

#endif
