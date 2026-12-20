#ifndef JPT_MESH_GPU_CASES_H
#define JPT_MESH_GPU_CASES_H

/* Squares 60 pixels wide, 2 m ahead in a 320x240 picture, drawn from the mesh store: each step opens a frame, draws with
 * mc_step and compares mc_pixels. The steps run in order on one renderer, so the store grows and starts over between them. */

#include <string.h>

#include "jpt_render_seam.h"

#define MC_WIDTH 320u
#define MC_HEIGHT 240u
#define MC_MESHES 4u
#define MC_INSTANCES 5u
#define MC_RED 0xFFFF0000u
#define MC_GREEN 0xFF00FF00u
#define MC_WHITE 0xFFFFFFFFu
#define MC_YELLOW 0xFFFFFF00u
#define MC_MAGENTA 0xFFFF00FFu
#define MC_FOG 0xFF0000FFu

enum { MC_DRAWS, MC_GROWTH, MC_NEW_LEVEL, MC_FOGGED, MC_CUT_OUT, MC_STEPS };
static const char* const mc_names[MC_STEPS] = { "instances, colours, batches and a mesh seen from behind", "a mesh the store gained",
                                                "the store of another level", "fog", "a cut-out texture" };

typedef struct {
    jpt_mesh_gpu_vertex_t corners[4u * MC_MESHES];
    uint32_t indices[6u * MC_MESHES];
    jpt_mesh_gpu_instance_t instances[MC_INSTANCES];
    uint32_t colours[2u * 4u * MC_INSTANCES];
    float fog_table[1024], fog_params[4];
} mc_scene_t;

typedef int (*mc_draw_fn)(void* ctx, const jpt_render_state_t* state, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw);

typedef struct {
    unsigned step, x, y;
    uint32_t rgb;
} mc_pixel_t;

static const mc_pixel_t mc_pixels[] = {
    { MC_DRAWS, 100, 120, 0xFF0000 }, { MC_DRAWS, 124, 120, 0xFF0000 }, { MC_DRAWS, 220, 120, 0x00FF00 }, { MC_DRAWS, 160, 60, 0xFFFF00 },
    { MC_DRAWS, 160, 120, 0 }, { MC_DRAWS, 60, 120, 0 }, { MC_DRAWS, 160, 200, 0 },
    { MC_GROWTH, 160, 120, 0xFFFFFF }, { MC_GROWTH, 100, 120, 0xFF0000 }, { MC_GROWTH, 220, 120, 0 },
    { MC_NEW_LEVEL, 100, 120, 0xFF0000 }, { MC_NEW_LEVEL, 124, 120, 0 }, { MC_NEW_LEVEL, 76, 120, 0 },
    { MC_FOGGED, 100, 120, 0x7F0080 }, { MC_FOGGED, 160, 120, 0 },
    { MC_CUT_OUT, 145, 120, 0x00FF00 }, { MC_CUT_OUT, 175, 120, 0 },
};
#define MC_PIXELS (sizeof mc_pixels / sizeof *mc_pixels)

/* The cut-out's left half is opaque green, its right half transparent white (BGRA). */
static const uint32_t mc_texels[4] = { 0xFF00FF00u, 0x00FFFFFFu, 0xFF00FF00u, 0x00FFFFFFu };

static inline void mc_mesh(mc_scene_t* s, unsigned mesh, float half, int front) {
    static const float sides[4][2] = { { -1, 1 }, { 1, 1 }, { 1, -1 }, { -1, -1 } };
    static const uint32_t order[6] = { 0, 1, 2, 0, 2, 3 };
    for (unsigned i = 0; i < 4; i++) {
        jpt_mesh_gpu_vertex_t* v = &s->corners[4u * mesh + i];
        memset(v, 0, sizeof *v);
        v->x = sides[i][0] * half;
        v->z = sides[i][1] * half;
        v->u = sides[i][0] > 0 ? 1.0f : 0.0f;
        v->v = sides[i][1] > 0 ? 0.0f : 1.0f;
        v->corner = i;
        v->plane[1] = front ? -1.0f : 1.0f;
    }
    for (unsigned i = 0; i < 6; i++) s->indices[6u * mesh + i] = 4u * mesh + order[i];
}

static inline void mc_instance(mc_scene_t* s, unsigned n, float x, float z, uint32_t colour) {
    jpt_mesh_gpu_instance_t* o = &s->instances[n];
    memset(o, 0, sizeof *o);
    for (unsigned i = 0; i < 3; i++) o->row[i][i] = 1.0f;
    o->row[0][3] = x;
    o->row[1][3] = 2.0f;
    o->row[2][3] = z;
    o->eye[0] = -x;
    o->eye[1] = -2.0f;
    o->eye[2] = -z;
    o->colour_base = 4u * n;
    for (unsigned i = 0; i < 4; i++) {
        s->colours[2u * (4u * n + i)] = colour;
        s->colours[2u * (4u * n + i) + 1u] = 0;
    }
}

static inline void mc_init(mc_scene_t* s) {
    const uint32_t one = 0x3F800000u;
    memset(s, 0, sizeof *s);
    mc_mesh(s, 0, .5f, 1);
    mc_mesh(s, 1, .5f, 1);
    mc_mesh(s, 2, .5f, 0);
    mc_mesh(s, 3, .5f, 1);
    mc_instance(s, 0, 0, 0, MC_MAGENTA);
    mc_instance(s, 1, -1, 0, MC_RED);
    mc_instance(s, 2, 1, 0, MC_GREEN);
    mc_instance(s, 3, 0, 0, MC_WHITE);
    mc_instance(s, 4, 0, 1, MC_YELLOW);
    s->fog_params[0] = .5f;
    memcpy(&s->fog_params[2], &one, 4);
    s->fog_params[3] = 255.0f;
}

static inline jpt_mesh_gpu_draw_t mc_draw(const mc_scene_t* s, uint32_t frame, unsigned mesh, uint32_t first, uint32_t count) {
    static const float projection[5] = { 120, 160, -120, 120, .1f };
    jpt_mesh_gpu_draw_t d;
    memset(&d, 0, sizeof d);
    d.frame = frame;
    d.instances = s->instances;
    d.instance_total = MC_INSTANCES - 1u;
    d.colours = s->colours;
    d.colour_total = 4u * MC_INSTANCES;
    memcpy(d.projection, projection, sizeof d.projection);
    d.depth_cap = .99f;
    d.depth_scale = d.scale_x = d.scale_y = 1.0f;
    d.near_y = .03f;
    d.far_y = 1000.0f;
    d.fog_slot = JPT_TERRAIN_NO_FOG;
    d.first_index = 6u * mesh;
    d.index_count = 6;
    d.first_instance = first;
    d.instance_count = count;
    return d;
}

/* The draws of a step, inside an open frame cleared to black with the fog table selected; base is the renderer's plain
 * state, texture the cut-out. Returns how many draws went wrong. */
static inline unsigned mc_step(unsigned step, mc_scene_t* s, jpt_render_state_t base, uint64_t texture, mc_draw_fn draw, void* ctx) {
    jpt_mesh_gpu_store_t store = { 0x4D43u, s->corners, 12, s->indices, 18 };
    const uint32_t frame = 10u * step + 1u;
    jpt_mesh_gpu_draw_t d;
    unsigned wrong = 0;
    if (step == MC_NEW_LEVEL) mc_mesh(s, 1, .25f, 1);
    if (step >= MC_GROWTH) {
        store.vertex_count = 4u * MC_MESHES;
        store.index_count = 6u * MC_MESHES;
    }
    if (step >= MC_NEW_LEVEL) store.serial++;
    switch (step) {
    case MC_DRAWS:
        d = mc_draw(s, frame, 1, 1, 2);
        wrong += !draw(ctx, &base, &store, &d);
        d = mc_draw(s, frame, 2, 3, 1);
        wrong += !draw(ctx, &base, &store, &d);
        d = mc_draw(s, frame + 1u, 0, 0, 1);
        d.instances = s->instances + 4;
        d.instance_total = 1;
        wrong += !draw(ctx, &base, &store, &d);

        d = mc_draw(s, frame + 1u, 3, 0, 1);
        wrong += draw(ctx, &base, &store, &d) != 0;
        d = mc_draw(s, frame + 2u, 1, 3, 2);
        wrong += draw(ctx, &base, &store, &d) != 0;
        d = mc_draw(s, frame + 2u, 1, 0, 1);
        d.fog_slot = 7;
        wrong += draw(ctx, &base, &store, &d) != 0;
        d.fog_slot = JPT_TERRAIN_NO_FOG;
        d.index_count = 5;
        wrong += draw(ctx, &base, &store, &d) != 0;
        break;
    case MC_GROWTH:
        d = mc_draw(s, frame, 1, 1, 1);
        wrong += !draw(ctx, &base, &store, &d);
        d = mc_draw(s, frame, 3, 3, 1);
        wrong += !draw(ctx, &base, &store, &d);
        break;
    case MC_FOGGED:
        base.fog_enable = 1;
        base.fog_color = MC_FOG;
        d = mc_draw(s, frame, 1, 1, 1);
        d.fog_slot = 0;
        wrong += !draw(ctx, &base, &store, &d);
        break;
    case MC_CUT_OUT:
        base.has_texture = 1;
        base.texture_id = texture;
        base.alpha_test = 1;
        base.alpha_func = 5; /* D3DCMP_GREATER */
        base.alpha_ref = 128;
        base.tex_min_filter = base.tex_mag_filter = 1; /* D3DTFN_POINT */
        d = mc_draw(s, frame, 3, 3, 1);
        wrong += !draw(ctx, &base, &store, &d);
        break;
    default:
        d = mc_draw(s, frame, 1, 1, 1);
        wrong += !draw(ctx, &base, &store, &d);
        break;
    }
    return wrong;
}

#endif
