#ifndef JPT_RENDER_SEAM_H
#define JPT_RENDER_SEAM_H

#include <stddef.h>
#include <stdint.h>

#include "jpt_lit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float sx, sy, sz, rhw;
    uint32_t diffuse;
    uint32_t specular;
    float tu, tv;
} jpt_render_vertex_t;

typedef enum {
    JPT_PRIM_POINTLIST = 1,
    JPT_PRIM_LINELIST = 2,
    JPT_PRIM_LINESTRIP = 3,
    JPT_PRIM_TRIANGLELIST = 4,
    JPT_PRIM_TRIANGLESTRIP = 5,
    JPT_PRIM_TRIANGLEFAN = 6
} jpt_render_prim_t;

typedef enum {
    JPT_TEXFMT_RGB565 = 0,
    JPT_TEXFMT_ARGB1555 = 1,
    JPT_TEXFMT_XRGB1555 = 2,
    JPT_TEXFMT_ARGB4444 = 3,
    JPT_TEXFMT_RGB888 = 4,
    JPT_TEXFMT_XRGB8888 = 5,
    JPT_TEXFMT_ARGB8888 = 6,
    JPT_TEXFMT_PAL8 = 7,
    JPT_TEXFMT_L8 = 8,
    JPT_TEXFMT_XRGB4444 = 9,
    JPT_TEXFMT_BGRA8888_PREPARED = 10
} jpt_render_tex_format_t;

typedef enum {
    JPT_LAYER_WORLD_3D = 0,
    JPT_LAYER_VIDEO = 1,
    JPT_LAYER_VIDEO_SUBTITLES = 2,
    JPT_LAYER_FRONTEND_HD = 3,
    JPT_LAYER_LOADING_HD = 4,
    JPT_LAYER_HOST_OVERLAYS = 5,
    JPT_LAYER_CURSOR = 6,
    JPT_LAYER_PRESENT = 7,
    JPT_LAYER_COUNT = 8
} jpt_render_layer_t;

typedef enum {
    JPT_TEX_FILTER_ORIGINAL = 0,
    JPT_TEX_FILTER_POINT = 1,
    JPT_TEX_FILTER_BILINEAR = 2,
    JPT_TEX_FILTER_TRILINEAR = 3,
    JPT_TEX_FILTER_ANISOTROPIC = 4
} jpt_render_filter_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    jpt_render_tex_format_t format;
    int has_colorkey;
    int standalone; /* an image of its own, not a slice of a shared one */
    uint32_t colorkey_lo;
    uint32_t colorkey_hi;
    const uint32_t* palette;
    int dynamic_hint;
    int has_alpha; /* only for JPT_TEXFMT_BGRA8888_PREPARED: the texels' alpha is meaningful */
    uint32_t mip_levels; /* above 1: BGRA8888_PREPARED chain, level 0 first, each level packed after the one before */
} jpt_render_tex_desc_t;

typedef struct {
    uint32_t z_enable;
    uint32_t z_write;
    uint32_t z_func;
    uint32_t z_bias;
    uint32_t alpha_blend;
    uint32_t src_blend;
    uint32_t dst_blend;
    uint32_t alpha_test;
    uint32_t alpha_ref;
    uint32_t alpha_func;
    uint32_t fog_enable;
    uint32_t fog_color;
    uint32_t specular_enable;
    uint32_t shade_mode;
    uint32_t cull_mode;
    uint32_t fill_mode;
    uint32_t colorkey_enable;
    uint32_t tex_map_blend;
    uint32_t tex_addr_u;
    uint32_t tex_addr_v;
    uint32_t tex_min_filter;
    uint32_t tex_mag_filter;
    uint32_t tex_mip_filter;
    uint32_t stencil_mark;
    uint32_t water_mode;
    uint32_t sky_mode;
    uint32_t shaded;            /* the vertices carry vertex_shade.h words in place of colours */
    int has_texture;
    uint64_t texture_id;
    uint64_t normal_id;         /* with lit: the normal map */
    const jpt_lit_draw_t* lit;  /* NULL: the vertices' own colours */
} jpt_render_state_t;

typedef struct {
    uint32_t guest_w, guest_h;
    uint32_t internal_w, internal_h;
    uint32_t window_w, window_h;
    int aspect_idx;
    int stretch;
    int vsync;
    uint32_t msaa;
    int texture_filter;
    uint32_t max_anisotropy;
    int ao_level;
    int water_refraction;
    int enhanced_sky;
    int fov_degrees;
} jpt_render_frame_config_t;

typedef struct {
    int32_t x, y;
    uint32_t w, h;
} jpt_render_rect_t;

/* A level's terrain mesh for persistent GPU buffers: points (quad x, quad y, height) and triangles. */
typedef struct {
    uint32_t serial;
    const float* points; /* three floats a point */
    uint32_t point_count;
    const uint32_t* indices;
    uint32_t index_count;
} jpt_terrain_mesh_t;

#define JPT_TERRAIN_PAGE_SLOTS 2048u
typedef struct {
    uint32_t slot, region, revision, side, levels;
    const uint32_t* bgra;
} jpt_terrain_page_t;

/* A level's ground as original materials in the GPU's own memory (TERRAIN-NATIVE-MATERIALS): a grid of material
 * triangle ids over the terrain's own square, the triangles' affine texture maps, each material's original pixels
 * with its mip chain, the base texture, and the game's light apart from the pixels. Built once a level. */
#define JPT_TERRAIN_TRIANGLES_MAX 0xFFFFu
typedef struct {
    uint32_t serial, revision;
    uint32_t side;                 /* light texels per side */
    float min_x, min_y, cell;      /* the square's corner and the quad units a grid texel spans */
    float base_uv[4];              /* u = qx * [0] + [1], v = qy * [2] + [3] */
    uint32_t bin_side, index_rows;
    const uint32_t* map;           /* bin_side rows of bin_side + 1 offsets */
    const uint32_t* indices;       /* triangle ids in descending height order, 1024 per row */
    const float* affine;           /* four float4s per triangle: UV planes, slice and three CCW corners */
    uint32_t triangles;
    const uint32_t* materials;     /* material_slices chains of material_side at every level, BGRA */
    uint32_t material_side, material_levels, material_slices;
    const uint32_t* base;          /* the base texture's chain, baseline */
    uint32_t base_side, base_levels;
    const uint8_t* light;          /* side * side * 2: the static light, then the moving shadow, in 1/255 of 31 */
    uint32_t dirty[4];             /* the light grid's changed texels since the renderer last read them, x0, y0, x1, y1 */
    uint32_t* uploaded;            /* the revision the renderer has taken the light at; it writes it after an upload */
    float light_rows[32];          /* the brightness of each light row, the brightest last */
} jpt_terrain_materials_t;

static inline int jpt_terrain_page_valid(const jpt_terrain_page_t* p) {
    if (!p || !p->bgra || p->slot >= JPT_TERRAIN_PAGE_SLOTS || !p->revision || !p->side || p->side > 384u) return 0;
    return p->levels >= 1u && p->levels <= 10u;
}

/* One range of the terrain mesh drawn as the guest's terrain batch would draw it (sub_005203F0, sub_0055D8B0):
 * camera = transform * (qx, qy, h, 1) with columns x, y, h, translation; then in legacy pixels
 * sx = x / y * projection[0] + projection[1] + offset[0], sy = z / y * projection[2] + projection[3] + offset[1],
 * rhw = projection[4] / y and its depth rhw * depth_scale, limited to 1 a pixel (to depth_cap a vertex on a Vulkan
 * device without depth clamp); fog alpha from the vertex_shade fog table fog_slot
 * at y. The first clip_count planes keep a point where edge[0] * x + edge[1] * z + edge[2] * y + edge[3] >= 0.
 * keep_depth: tested against the depth buffer without writing it, and shaded for ambient occlusion as the ground it
 * draws again. */
#define JPT_TERRAIN_CLIP_PLANES 6u
typedef struct {
    float transform[12];
    float projection[5];
    float offset[2];
    float depth_cap;
    float near_y, far_y;
    float uv[4];        /* u = qx * uv[0] + uv[1], v = qy * uv[2] + uv[3] */
    float scale_x, scale_y; /* target pixels per legacy pixel */
    uint32_t fog_slot;  /* JPT_TERRAIN_NO_FOG: alpha 255 */
    uint32_t serial;    /* of the mesh the range belongs to */
    uint32_t first, count;
    float depth_scale;  /* 0: 1 */
    uint32_t clip_count;
    float clip[JPT_TERRAIN_CLIP_PLANES][4];
    uint32_t keep_depth;
    const jpt_terrain_page_t* page; /* borrowed until submission, NULL uses the bound legacy texture */
    const jpt_terrain_materials_t* materials; /* with original materials: uv is the quad position, page is NULL */
    const jpt_render_vertex_t* fan; /* count clipped TL vertices in guest pixels, borrowed until submission */
} jpt_terrain_draw_t;

#define JPT_TERRAIN_NO_FOG 0xFFFFFFFFu

/* The four-float plane a renderer passes for clip plane i of a terrain range: unused planes keep everything ahead. */
static inline void jpt_terrain_clip_plane(const jpt_terrain_draw_t* d, unsigned i, float out[4]) {
    const int used = i < d->clip_count && i < JPT_TERRAIN_CLIP_PLANES;
    out[0] = used ? d->clip[i][0] : 0.0f;
    out[1] = used ? d->clip[i][1] : 0.0f;
    out[2] = used ? d->clip[i][2] : 1.0f;
    out[3] = used ? d->clip[i][3] : 0.0f;
}

static inline float jpt_terrain_depth_scale(const jpt_terrain_draw_t* d) {
    return d->depth_scale > 0.0f ? d->depth_scale : 1.0f;
}

/* Static meshes kept in GPU buffers (mesh_draw.c): every corner of every polygon once, in the mesh's own space, with
 * its polygon's plane so that the vertex shader drops a polygon facing away from the instance's eye as
 * CMeshIterator::bBackface does (plane . eye + d - 0.0002 <= 0). */
typedef struct {
    float x, y, z, u, v;
    uint32_t corner; /* the corner's index in its mesh: the instance's colours start at colour_base */
    float plane[4];
} jpt_mesh_gpu_vertex_t;

typedef struct {
    uint32_t serial; /* changes when the arrays start over; until then they only grow */
    const jpt_mesh_gpu_vertex_t* vertices;
    uint32_t vertex_count;
    const uint32_t* indices;
    uint32_t index_count;
} jpt_mesh_gpu_store_t;

/* One instance: camera = rows * (x, y, z, 1), the eye in the mesh's space, and where its corners' Direct3D colour and
 * specular words start in the frame's colours. */
typedef struct {
    float row[3][4];
    float eye[3];
    uint32_t colour_base;
} jpt_mesh_gpu_instance_t;

/* An index range of the store drawn once per instance in [first_instance, first_instance + instance_count), as the
 * terrain range is projected (jpt_terrain_draw_t), with the state's texture. frame changes when the instances or the
 * colours do. */
typedef struct {
    uint32_t frame;
    const jpt_mesh_gpu_instance_t* instances;
    uint32_t instance_total;
    const uint32_t* colours; /* colour_total pairs of diffuse and specular words */
    uint32_t colour_total;
    float projection[5];
    float offset[2];
    float depth_cap, depth_scale, near_y, far_y;
    float scale_x, scale_y;
    uint32_t fog_slot;
    uint32_t first_index, index_count, first_instance, instance_count;
} jpt_mesh_gpu_draw_t;

/* The vertex_shade fog tables a terrain range's fog_slot indexes: 1024 entries and 4 constants a table. */
typedef struct {
    const float* tables;
    const float* params;
    uint32_t count;
} jpt_terrain_fog_t;


#ifdef __cplusplus
}
#endif

#endif
