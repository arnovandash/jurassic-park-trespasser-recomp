/* The WTD maps the game's clipped terrain polygons to permanent world-space texture regions, composed at level load. */
#ifndef JPT_STABLE_TERRAIN_H
#define JPT_STABLE_TERRAIN_H

#include <stddef.h>
#include <stdint.h>

#include "jpt_groff.h"
#include "jpt_lit.h"
#include "jpt_render_seam.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Draws a range through the guest's IDirect3DDevice3 `device`; 0 when it was not drawn. */
typedef int (*stable_terrain_drawer_t)(uint32_t device, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw);

/* Why a draw of the ground outside the mesh batch was not drawn from the mesh. */
enum {
    STABLE_TERRAIN_GATE_PAGE_INACTIVE,   /* a page while the level's ground is the game's own */
    STABLE_TERRAIN_GATE_PAGE_NO_MESH,    /* a page in a frame whose ground the host did not draw on that device */
    STABLE_TERRAIN_GATE_PAGE_PRIMITIVE,  /* a page drawn as anything but a TL fan */
    STABLE_TERRAIN_GATE_PAGES_FULL,      /* a page the batch bound that the page table had no room for */
    STABLE_TERRAIN_GATE_FAN_NO_POLYGON,  /* the overlap fans: no polygon being drawn */
    STABLE_TERRAIN_GATE_FAN_STATE,
    STABLE_TERRAIN_GATE_FAN_SHAPE,       /* not a prerasterised hardware polygon of this vertex count (a split one) */
    STABLE_TERRAIN_GATE_FAN_UNCOVERED,   /* its texture is not a terrain texture the mesh covered this frame */
    STABLE_TERRAIN_GATE_FAN_RING,        /* the fan is not the polygon's own ring */
    STABLE_TERRAIN_GATE_FAN_DRAW,        /* the mesh and the materials both failed to draw it */
    STABLE_TERRAIN_GATES
};

typedef struct {
    unsigned long long batches, stable_batches, polygons_replaced, nodes_drawn, draw_failures;
    unsigned long long unmapped_batches, refused_batches, records_full;
    unsigned long long height_samples, height_matches, light_updates;
    unsigned long long pages_redrawn, pages_fallback, pages_left_out;
    unsigned long long gates[STABLE_TERRAIN_GATES];
    unsigned long long polygons_restored, restore_draws, restore_failures, fans_left_out;
    unsigned long long polygons_left_out; /* replaced without the game preparing or sending them */
    unsigned long long fans_biased, fans_dropped; /* overlap fans: redrawn at the game's own bias, or left out */
    /* Triangle lists of the ground with only the moving shadows' nodes; made whole as no polygon of one was seen; whose
     * frame the mesh did not draw. */
    unsigned long long lists_short, lists_repeated, lists_missed;
    unsigned materials_triangles, map_side;
    uint32_t points, triangles;
    float map_density;
    int ready, refused;
} stable_terrain_stats_t;

/* With a drawer: the guest override and the region observers; without one the guest draws its terrain. */
typedef int (*stable_terrain_lights_t)(uint32_t texture, jpt_lit_lights_t* lights, float* diffuse, float gamma[514]);
void stable_terrain_install(stable_terrain_drawer_t drawer, stable_terrain_lights_t lights);
/* After stable_terrain_install: while the mesh draws the whole ground, the game prepares only the triangles its moving
 * shadows need and the few that bring the draw. `visit` is the game's 0x0049CE90. */
void stable_terrain_install_lists(void (*visit)(void));
int stable_terrain_enabled(void);
/* The world file the game is about to read: its wavelet terrain meshed for the level, or the guest's own terrain. */
void stable_terrain_world_loaded(const char* path, const jpt_groff_t* world);
/* A level's wavelet terrain file read by the caller; 0 when the game's own terrain is drawn. */
int stable_terrain_load(const char* source, const uint8_t* bytes, size_t length);
/* The loaded level's ground materials from its world: the original textures and their fixed world-space distribution.
 * Only a level with both draws its own terrain. */
int stable_terrain_materials(const char* path, const jpt_groff_t* world);
/* Return true only if this draw has already been submitted. */
int stable_terrain_skip_draw(uint32_t type, uint32_t fvf, uint32_t vertices_va, uint32_t count);
void stable_terrain_stats(stable_terrain_stats_t* out);
/* The level still loaded: its summary and resources, before the session ends. */
void stable_terrain_shutdown(void);
uint32_t stable_terrain_set_polygon(uint32_t polygon);
/* Whether the DirectDraw surface `surface` is the render target of the guest device `device` inside a scene. */
typedef int (*stable_terrain_target_t)(uint32_t device, uint32_t surface);
void stable_terrain_set_scene_target(stable_terrain_target_t scene_target);
/* Asked as they are drawn: whether software polygons are tested against the scene's depth. The ground in front of one then
 * hides it, so it is not drawn again and the game's fans that would are left out. NULL, as at the start: they are not. */
void stable_terrain_set_depth_tested(int (*tested)(void));
/* After the game's DrawPolygon: `polygon` was rasterised into `surface`, 0 when it locked none. */
void stable_terrain_polygon_drawn(uint32_t polygon, uint32_t surface);
/* SetTextureMemSize has released every terrain page: their texture handles can now name anything. */
void stable_terrain_pages_purged(void);

#ifdef __cplusplus
}
#endif

#endif
