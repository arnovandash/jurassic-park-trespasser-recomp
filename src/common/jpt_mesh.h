#ifndef JPT_MESH_H
#define JPT_MESH_H

#include <stdint.h>

#include "jpt_geometry_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A whole CMesh (GeomDBase/Mesh.hpp) decoded once per world, and whether the GPU mesh path may draw it in place of the
 * game's per-polygon pipeline. */

#define JPT_MESH_MAX_ITEMS 65535u
#define JPT_MESH_MAX_CORNERS 32u

/* SPolygon bit fields, lowest bit first; DEGENERATE marks a polygon without a finite plane, whose mesh stays the game's,
 * and NO_AREA one whose world area is unusable, which drawing never reads. */
enum { JPT_MESH_OCCLUDE = 1u, JPT_MESH_CACHE = 2u, JPT_MESH_CURVED = 4u, JPT_MESH_HIDDEN = 8u, JPT_MESH_DEGENERATE = 0x10u,
       JPT_MESH_NO_AREA = 0x20u };
#define JPT_MESH_NOT_DRAWN (JPT_MESH_OCCLUDE | JPT_MESH_HIDDEN | JPT_MESH_DEGENERATE)
/* CShape::rPolyPlaneThicknessDefault: the back face test's margin. */
#define JPT_MESH_PLANE_THICKNESS 0.0002f

/* ERenderFeature bits of CTexture::seterfFeatures (Renderer/RenderDefs.hpp). */
enum {
    JPT_ERF_COPY = 1u << 0,
    JPT_ERF_LIGHT_SHADE = 1u << 1,
    JPT_ERF_TEXTURE = 1u << 2,
    JPT_ERF_TRANSPARENT = 1u << 3,
    JPT_ERF_BUMP = 1u << 4,
    JPT_ERF_DRAW_CLIP = 1u << 5,
    JPT_ERF_ALPHA_COLOUR = 1u << 6,
    JPT_ERF_SOURCE_TERRAIN = 1u << 23,
    JPT_ERF_SOURCE_WATER = 1u << 24,
};
#define JPT_ERF_TILE_UV (1u << 29)
#define JPT_ERF_TILE_U (1u << 30)
#define JPT_ERF_TILE_V (1u << 31)

typedef struct {
    uint8_t polygons, vertex_pointers, vertices, points, surfaces, volume_max;
    uint8_t cacheable, always_face, unlit;
    uint8_t polygon_stride, polygon_corners, polygon_plane, polygon_surface, polygon_bits, polygon_bump, polygon_area;
    uint8_t vertex_stride, vertex_point, vertex_normal, vertex_uv, vertex_index, vertex_point_index;
    uint8_t surface_stride, texture_features;
} jpt_mesh_layout_t;

enum { JPT_MESH_ONE_TILE_U = 1u, JPT_MESH_ONE_TILE_V = 2u };

typedef struct {
    float normal[3], uv[2];
    uint32_t point;
} jpt_mesh_vertex_t;

typedef struct {
    float plane[4], area;
    uint32_t first, count, surface;
    uint8_t bits, bump;
    uint8_t one_tile; /* JPT_MESH_ONE_TILE_*: the axes its texture coordinates do not repeat on */
} jpt_mesh_polygon_t;

typedef struct {
    uint32_t texture, features;
} jpt_mesh_surface_t;

typedef struct {
    uint32_t mesh;
    uint32_t point_count, vertex_count, polygon_count, corner_count, surface_count;
    float (*points)[3];
    jpt_mesh_vertex_t* vertices;
    jpt_mesh_polygon_t* polygons;
    uint16_t* corners; /* vertex indices, polygon by polygon */
    jpt_mesh_surface_t* surfaces;
    float volume_max[3];
    uint8_t cacheable, always_face, unlit;
    uint32_t id; /* never the same for two decodes */
} jpt_mesh_t;

typedef enum {
    JPT_MESH_DECODED,
    JPT_MESH_FAIL_HEADER,
    JPT_MESH_FAIL_COUNTS,
    JPT_MESH_FAIL_MEMORY,
    JPT_MESH_FAIL_POINTS,
    JPT_MESH_FAIL_VERTEX_READ,
    JPT_MESH_FAIL_VERTEX_POINT,
    JPT_MESH_FAIL_VERTEX_POINT_INDEX,
    JPT_MESH_FAIL_VERTEX_VALUES,
    JPT_MESH_FAIL_SURFACE,
    JPT_MESH_FAIL_POLYGON_READ,
    JPT_MESH_FAIL_POLYGON_RING,
    JPT_MESH_FAIL_POLYGON_SURFACE,
    JPT_MESH_FAIL_CORNER,
    JPT_MESH_FAILURES
} jpt_mesh_failure_t;

typedef enum {
    JPT_MESH_ACCEPTED,
    JPT_MESH_REJECT_DECODE,
    JPT_MESH_REJECT_BUMP,
    JPT_MESH_REJECT_IMAGE_CACHE,
    JPT_MESH_REJECT_DRAW_CLIP,
    JPT_MESH_REJECT_ALPHA,
    JPT_MESH_REJECT_NO_TEXTURE,
    JPT_MESH_REJECT_WATER,
    JPT_MESH_REJECT_NO_PLANE,
    JPT_MESH_VERDICTS
} jpt_mesh_verdict_t;

typedef struct {
    jpt_mesh_verdict_t verdict;
    uint32_t drawn, skipped, curved, transparent, no_area, rejected[JPT_MESH_VERDICTS];
} jpt_mesh_review_t;

const jpt_mesh_layout_t* jpt_mesh_layout(unsigned lift);
const char* jpt_mesh_verdict_name(jpt_mesh_verdict_t verdict);
const char* jpt_mesh_failure_name(jpt_mesh_failure_t failure);

/* 1 with *out filled (free with jpt_mesh_free); 0 when the mesh is unreadable, inconsistent or too large, with the first
 * check that failed in *why when why is not NULL. */
int jpt_mesh_decode(jpt_mesh_t* out, const jpt_mesh_layout_t* layout, jpt_geometry_read_fn read, void* ctx, uint32_t mesh,
                    jpt_mesh_failure_t* why);
void jpt_mesh_free(jpt_mesh_t* mesh);
/* The address mode to draw a polygon with. The game wraps a whole texture once one polygon repeats it, and filtering then
 * lines the edges of the others with the opposite side of the picture: seen on transparent ones, held to their tile here. */
uint8_t jpt_mesh_address(const jpt_mesh_polygon_t* polygon, uint8_t address, int transparent);

/* Occlusion-only, hidden and degenerate polygons are skipped, not drawn; any polygon only the game's own path draws rejects the mesh,
 * the first such reason in polygon order naming the verdict. */
void jpt_mesh_review(const jpt_mesh_t* mesh, jpt_mesh_review_t* out);

/* Decoded meshes and their reviews by mesh address; a new world empties it. */
typedef struct {
    uint32_t mesh, polygons_data, points_data, polygon_count;
    jpt_mesh_t* decoded;
    jpt_mesh_failure_t failure;
    jpt_mesh_review_t review;
} jpt_mesh_entry_t;

typedef struct {
    jpt_mesh_entry_t* slots;
    uint32_t capacity, used, world;
    unsigned long long decodes, failures, refreshes, failed[JPT_MESH_FAILURES];
} jpt_mesh_cache_t;

const jpt_mesh_entry_t* jpt_mesh_cache_get(jpt_mesh_cache_t* cache, uint32_t world, const jpt_mesh_layout_t* layout,
                                           jpt_geometry_read_fn read, void* ctx, uint32_t mesh);
void jpt_mesh_cache_clear(jpt_mesh_cache_t* cache);

/* The game's lighting of one instance of an accepted mesh, captured from the render polygons CRenderShape appends to
 * CPipelineHeap::darpolyPolygons: a face value or per-vertex values for each corner. A polygon the game clipped or split
 * for fog lends the corners it kept, and is lit once every corner has been seen. */
#define JPT_RENDER_LIGHT_SHADE (1u << 1)
#define JPT_RENDER_LIGHT (1u << 17)

typedef struct {
    uint8_t polygon_stride, polygon_vertices, polygon_features, polygon_texture, polygon_face_light, polygon_address;
    uint8_t vertex_camera, vertex_intensity, vertex_uv;
} jpt_render_layout_t;

typedef struct {
    uint32_t instance, mesh;
    uint32_t corner_count, polygon_count, lit_polygons, drawable_polygons;
    float* light;       /* per corner */
    uint32_t* features; /* per polygon, the render polygon's features when it was lit */
    uint8_t* lit;       /* per polygon */
    uint8_t* address;   /* per polygon, its EAddressMode */
    uint8_t* seen;      /* per corner */
    uint32_t* colour;   /* per corner, the Direct3D colour and specular of its light, valid while colour_ok */
    uint8_t* colour_ok;
    uint8_t mip_asked;  /* the finest texture level the host last sent it back to the game for, JPT_MESH_MIP_NONE when none */
    uint32_t mip_next, mip_wait; /* jpt_mesh_mip_ask: the frame to ask again at, and the wait that led to it */
    uint32_t game_frame; /* the last frame the game drew it */
    uint32_t game_until; /* the game keeps drawing it up to this frame */
    float pose[8];       /* the instance's world presence (position, rotation, scale) every lit polygon's light is for */
    uint8_t posed;
} jpt_mesh_lighting_t;

typedef struct {
    uint32_t matched, unmatched;
} jpt_mesh_capture_t;

const jpt_render_layout_t* jpt_render_layout(unsigned lift);

/* Matches the render polygons [first, end) of the array at `data` to the mesh's polygons in order (texture, UVs and
 * camera-space points through object_to_camera) and stores their lighting; clipped or fog-split polygons match none. */
jpt_mesh_capture_t jpt_mesh_capture_lighting(jpt_mesh_lighting_t* lighting, const jpt_mesh_t* mesh, const float object_to_camera[12],
                                             const jpt_render_layout_t* layout, jpt_geometry_read_fn read, void* ctx, uint32_t data,
                                             uint32_t first, uint32_t end);
int jpt_mesh_lighting_complete(const jpt_mesh_lighting_t* lighting);
/* A shaded polygon the game has not lit takes its corners' light from lit shaded polygons on the same mesh vertices (the
 * game lights each vertex once) and its render features and address mode from a lit one of its surface (the game sets
 * them per texture); flat polygons keep waiting for the game. */
void jpt_mesh_lighting_share(jpt_mesh_lighting_t* lighting, const jpt_mesh_t* mesh);
/* The game's CLightList::cvGetLighting for one corner of a polygon (corner UINT32_MAX: the face, as a flat polygon is
 * lit); negative when it could not be asked. */
typedef float (*jpt_mesh_light_fn)(void* ctx, uint32_t polygon, uint32_t corner);
/* The render settings' features (CRenderer::pSettings->seterfState) and whether the light list is positional. */
typedef struct {
    uint32_t state;
    int positional;
} jpt_mesh_light_scene_t;
/* Lights the polygons the game has not lit, through `light`, as CRenderShape would: features and address mode from a lit
 * polygon of the same surface or, with `scene` and no such polygon, from the texture; per vertex when those features
 * shade, else once for the face. Stops once `budget` lights were asked (*asked: how many); returns the polygons lit. */
uint32_t jpt_mesh_lighting_compute(jpt_mesh_lighting_t* lighting, const jpt_mesh_t* mesh, jpt_mesh_light_fn light, void* ctx,
                                   const jpt_mesh_light_scene_t* scene, uint32_t budget, uint32_t* asked);
/* Whether a lit polygon takes its light from the scene's lights, so that it changes as the instance turns. */
int jpt_mesh_lighting_varies(const jpt_mesh_lighting_t* lighting, const jpt_mesh_t* mesh);
/* Lights again every lit polygon whose features light it, as the game does each frame for a mesh that turns to face the
 * camera; 0 when a light failed or `budget` would be passed. */
int jpt_mesh_lighting_relight(jpt_mesh_lighting_t* lighting, const jpt_mesh_t* mesh, jpt_mesh_light_fn light, void* ctx,
                              uint32_t budget, uint32_t* asked);
/* Whether a movable instance's world presence {x, y, z, w, i, j, k, scale} moved or turned past what its light shows since
 * the pose its lighting was recorded for. A first pose is recorded as it is; a later one only once every lit polygon was
 * lit for it, as the game lights only the polygons it draws. */
int jpt_mesh_lighting_moved(const jpt_mesh_lighting_t* lighting, const float pose[8]);
void jpt_mesh_lighting_set_pose(jpt_mesh_lighting_t* lighting, const float pose[8]);

/* The camera's position in the object's space from object_to_camera (camera = p.x * m[0..2] + p.y * m[3..5] +
 * p.z * m[6..8] + m[9..11]); 0 when the transform has no inverse. */
int jpt_mesh_eye(const float object_to_camera[12], float eye[3]);

/* CCamera::ProjectVertices for a perspective camera, in the normalised camera space object_to_camera leads to. */
typedef struct {
    float scale[2], origin[2]; /* tlr2Project x and y */
    float near_clip, far_clip, inv_z;
} jpt_mesh_camera_t;

typedef struct {
    float x, y, rhw, depth;
    float cx, cz; /* camera space, with depth its y */
} jpt_mesh_screen_t;

/* Every point of the mesh on the screen; points nearer than near_clip keep only their camera position, for clipping.
 * 0 when none lies past the near plane. */
int jpt_mesh_project(const jpt_mesh_t* mesh, const float object_to_camera[12], const jpt_mesh_camera_t* camera,
                     jpt_mesh_screen_t* out);

/* The drawable polygons facing `eye` (CMeshIterator::bBackface) and, given the projected points, not wholly off one
 * edge of the camera's screen, written to out; *unlit counts those without captured lighting, which only the game's
 * own path can light. */
uint32_t jpt_mesh_visible(const jpt_mesh_t* mesh, const jpt_mesh_lighting_t* lighting, const float eye[3],
                          const jpt_mesh_screen_t* screens, const jpt_mesh_camera_t* camera, uint32_t* out, uint32_t* unlit);

/* A screen rectangle and the farthest depth inside it, as CRenderPolygon keeps v2ScreenMinInt, v2ScreenMaxInt and fMaxZ. */
typedef struct {
    int32_t x0, y0, x1, y1;
    float near_depth, far_depth;
} jpt_mesh_rect_t;

/* A point nearer than near_clip makes the rectangle the whole plane. */
void jpt_mesh_screen_rect(const jpt_mesh_screen_t* screens, uint32_t count, float near_clip, jpt_mesh_rect_t* out);
/* RemovePrerasterized's rule: whether a polygon drawn ahead of the depth sort would be painted over by one of these
 * software polygons, grown by margin pixels, that overlaps it and reaches behind it. */
int jpt_mesh_rects_hit(const jpt_mesh_rect_t* software, uint32_t count, const jpt_mesh_rect_t* drawn, int32_t margin);
typedef enum { JPT_MESH_SOFTWARE_CLEAR, JPT_MESH_SOFTWARE_BEHIND, JPT_MESH_SOFTWARE_CROSSING } jpt_mesh_software_t;
/* Whether a software polygon overlaps `drawn` and lies wholly behind it, so that `drawn` is right once drawn after it. */
int jpt_mesh_rect_behind(const jpt_mesh_rect_t* software, const jpt_mesh_rect_t* drawn, int32_t margin);
/* Of the software polygons jpt_mesh_rects_hit finds: none, all wholly behind (*behind counts them, when given), or one
 * crossing drawn's depth, which only the depth sort can order. */
jpt_mesh_software_t jpt_mesh_rects_relation(const jpt_mesh_rect_t* software, uint32_t count, const jpt_mesh_rect_t* drawn,
                                            int32_t margin, uint32_t* behind);
/* CRenderPolygon::SetMipLevel through CTexture::iSelectMipLevel: the level the game picks for a polygon of this screen
 * and texture area, given each level's width x height. */
#define JPT_MESH_MIP_NONE 0xFFu
typedef struct {
    float threshold, smallest_area; /* CTexture::fMipmapThreshold, fUseSmallestMipArea */
    uint32_t use;                   /* emuMipUse: 1 the smallest level only, 2 never the largest */
} jpt_mesh_mip_rule_t;
uint32_t jpt_mesh_mip_level(const jpt_mesh_mip_rule_t* rule, const float* texels, uint32_t count, float screen_area, float uv_area);
/* SetMipLevel's hardware step: a level without a Direct3D picture whose larger side passes the driver's recommended
 * size gives way to the next smaller one, once. */
uint32_t jpt_mesh_mip_capped(uint32_t level, uint32_t count, int resident, uint32_t dim, uint32_t max_dim);
/* The level to bind for one wanted: itself when resident (*held 1), else the nearest smaller resident one, else the
 * nearest larger; JPT_MESH_MIP_NONE when none is. */
uint32_t jpt_mesh_mip_bound(const uint8_t* resident, uint32_t count, uint32_t want, int* held);
/* Whether the instance goes to the game in `frame` for the level `missing` (JPT_MESH_MIP_NONE: none is), which only a draw
 * of the game's loads. It reads the level from disk behind the frame and uploads within a time limit, so one draw may not
 * bring it: asked at once for a finer level, then again after a wait that doubles up to JPT_MESH_MIP_WAIT_MOST frames. */
#define JPT_MESH_MIP_WAIT_FIRST 8u
#define JPT_MESH_MIP_WAIT_MOST 128u
int jpt_mesh_mip_ask(jpt_mesh_lighting_t* lighting, uint32_t missing, uint32_t frame);
/* Direct3D pictures of mesh texture levels below the first, by picture: one entry per slot, a newer picture taking the
 * slot of an older one, since every use checks the entry against the game's texture again. */
#define JPT_MESH_PICTURES 4096u
typedef struct {
    uint32_t picture, texture, level;
} jpt_mesh_picture_t;
typedef struct {
    jpt_mesh_picture_t slots[JPT_MESH_PICTURES];
} jpt_mesh_pictures_t;
void jpt_mesh_pictures_note(jpt_mesh_pictures_t* table, uint32_t picture, uint32_t texture, uint32_t level);
const jpt_mesh_picture_t* jpt_mesh_pictures_find(const jpt_mesh_pictures_t* table, uint32_t picture);
void jpt_mesh_pictures_forget(jpt_mesh_pictures_t* table, uint32_t picture);
void jpt_mesh_pictures_clear(jpt_mesh_pictures_t* table);
/* The polygon's screen and texture areas as SetArea and SetMipLevel sum them; a corner nearer than near_clip, which
 * the game clips to the screen's edge, makes the screen area infinite. */
void jpt_mesh_polygon_areas(const jpt_mesh_t* mesh, uint32_t polygon, const jpt_mesh_screen_t* screens, float near_clip,
                            float* screen_area, float* uv_area);
/* The screen rectangle and depth range of one polygon's corners, as jpt_mesh_screen_rect. */
void jpt_mesh_polygon_rect(const jpt_mesh_t* mesh, uint32_t polygon, const jpt_mesh_screen_t* screens, float near_clip,
                           jpt_mesh_rect_t* out);
/* jpt_mesh_rects_relation, and where the whole instance's rectangle finds a crossing, the same question per visible
 * polygon (its rectangle in polygons): a software polygon wholly behind every polygon it overlaps waits, one wholly in
 * front of every one is drawn after it by the depth sort when nearer than all that wait, anything else crosses. With
 * BEHIND, *wait is the rectangle jpt_mesh_late_count_off counts the waited-for polygons off against (drawn, its far
 * depth brought to the nearest of them). */
jpt_mesh_software_t jpt_mesh_polygons_relation(const jpt_mesh_rect_t* software, uint32_t count, const jpt_mesh_rect_t* drawn,
                                               const jpt_mesh_rect_t* polygons, uint32_t polygon_count, int32_t margin,
                                               jpt_mesh_rect_t* wait);
/* A software polygon was drawn: each waiting instance (pending[k] > 0) it lies wholly behind counts it off. Returns how
 * many now wait for nothing, their indices in ready. */
uint32_t jpt_mesh_late_count_off(const jpt_mesh_rect_t* software, const jpt_mesh_rect_t* instances, uint32_t count,
                                 uint32_t* pending, uint32_t* ready);

typedef struct {
    jpt_mesh_lighting_t* slots;
    uint32_t capacity, used, world;
    uint32_t moves; /* counts the times slots moved or a slot's arrays were freed */
} jpt_mesh_lightings_t;

/* The lighting record of (instance, mesh), created empty for `mesh`; NULL when out of memory. A new world empties it. */
jpt_mesh_lighting_t* jpt_mesh_lighting_get(jpt_mesh_lightings_t* table, uint32_t world, uint32_t instance, const jpt_mesh_t* mesh);
void jpt_mesh_lightings_clear(jpt_mesh_lightings_t* table);
/* The record of (instance, mesh address), or NULL. */
jpt_mesh_lighting_t* jpt_mesh_lighting_find(const jpt_mesh_lightings_t* table, uint32_t instance, uint32_t mesh);

#ifdef __cplusplus
}
#endif

#endif
