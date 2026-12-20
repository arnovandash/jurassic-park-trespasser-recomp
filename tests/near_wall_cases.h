#ifndef JPT_NEAR_WALL_CASES_H
#define JPT_NEAR_WALL_CASES_H

/* A long wall beside the camera, from 2 m ahead to 1 m behind it, and a picture across the whole screen 1 m ahead, drawn
 * after it: the wall hides the picture left of sx 124 and nowhere else, whatever its nearest corners are. */

#include <string.h>

#include "jpt_render_seam.h"

#define NW_WIDTH 320u
#define NW_HEIGHT 240u
#define NW_SERIAL 0x4E57u
#define NW_INV_Z .1f
#define NW_NEAR .03f
#define NW_LIMIT .99f
#define NW_WALL 0xFFFFFFFFu
#define NW_BEHIND 0xFFFF0000u

static const float nw_points[12] = { -.3f, 2, 1, -.3f, -1, 1, -.3f, -1, -1, -.3f, 2, -1 };
static const uint32_t nw_indices[6] = { 0, 1, 2, 0, 2, 3 };
static const float nw_projection[5] = { 120, 160, -120, 120, NW_INV_Z };
static const struct {
    unsigned x;
    int wall;
} nw_pixels[] = { { 10, 1 }, { 60, 1 }, { 100, 1 }, { 110, 1 }, { 120, 1 }, { 130, 0 }, { 138, 0 }, { 200, 0 } };
#define NW_PIXELS (sizeof nw_pixels / sizeof *nw_pixels)

static inline void nw_vertex(jpt_render_vertex_t* v, float sx, float sy, float rhw, uint32_t colour) {
    memset(v, 0, sizeof *v);
    v->sx = sx;
    v->sy = sy;
    v->sz = rhw < NW_LIMIT ? rhw : NW_LIMIT;
    v->rhw = rhw;
    v->diffuse = colour;
    v->specular = 0xFF000000u;
}

/* The wall as the game sends it: cut at the near plane, its depth held at the limit a corner at a time. */
static inline void nw_fan(jpt_render_vertex_t v[4]) {
    for (unsigned i = 0; i < 4; ++i) {
        const float* p = nw_points + 3u * i;
        const float y = p[1] < NW_NEAR ? NW_NEAR : p[1];
        nw_vertex(&v[i], p[0] / y * 120.0f + 160.0f, p[2] / y * -120.0f + 120.0f, NW_INV_Z / y, NW_WALL);
    }
}

static inline void nw_behind(jpt_render_vertex_t v[4]) {
    nw_vertex(&v[0], 0, 0, NW_INV_Z, NW_BEHIND);
    nw_vertex(&v[1], (float)NW_WIDTH, 0, NW_INV_Z, NW_BEHIND);
    nw_vertex(&v[2], (float)NW_WIDTH, (float)NW_HEIGHT, NW_INV_Z, NW_BEHIND);
    nw_vertex(&v[3], 0, (float)NW_HEIGHT, NW_INV_Z, NW_BEHIND);
}

static inline jpt_terrain_mesh_t nw_terrain(void) {
    const jpt_terrain_mesh_t m = { NW_SERIAL, nw_points, 4, nw_indices, 6 };
    return m;
}

static inline jpt_terrain_draw_t nw_terrain_draw(void) {
    jpt_terrain_draw_t d;
    memset(&d, 0, sizeof d);
    d.transform[0] = d.transform[4] = d.transform[8] = 1;
    memcpy(d.projection, nw_projection, sizeof d.projection);
    d.depth_cap = NW_LIMIT;
    d.near_y = NW_NEAR;
    d.far_y = 1000;
    d.scale_x = d.scale_y = 1;
    d.fog_slot = JPT_TERRAIN_NO_FOG;
    d.serial = NW_SERIAL;
    d.count = 6;
    return d;
}

/* The wall as one instance of the mesh store; the draws point into the struct itself. */
typedef struct {
    jpt_mesh_gpu_vertex_t corners[4];
    jpt_mesh_gpu_instance_t instance;
    uint32_t colours[8];
    jpt_mesh_gpu_store_t store;
    jpt_mesh_gpu_draw_t draw;
} nw_mesh_t;

static inline void nw_mesh(nw_mesh_t* m) {
    jpt_mesh_gpu_draw_t* d = &m->draw;
    memset(m, 0, sizeof *m);
    for (unsigned i = 0; i < 4; ++i) {
        memcpy(&m->corners[i].x, nw_points + 3u * i, 3 * sizeof(float));
        m->corners[i].corner = i;
        m->corners[i].plane[3] = 1;
        m->colours[2 * i] = NW_WALL;
    }
    for (unsigned i = 0; i < 3; ++i) m->instance.row[i][i] = 1;
    m->store.serial = NW_SERIAL;
    m->store.vertices = m->corners;
    m->store.vertex_count = 4;
    m->store.indices = nw_indices;
    m->store.index_count = 6;
    d->frame = NW_SERIAL;
    d->instances = &m->instance;
    d->instance_total = d->instance_count = 1;
    d->colours = m->colours;
    d->colour_total = 4;
    memcpy(d->projection, nw_projection, sizeof d->projection);
    d->depth_cap = NW_LIMIT;
    d->depth_scale = d->scale_x = d->scale_y = 1;
    d->near_y = NW_NEAR;
    d->far_y = 1000;
    d->fog_slot = JPT_TERRAIN_NO_FOG;
    d->index_count = 6;
}

#endif
