#ifndef JPT_TERRAIN_MATERIAL_FIXTURE_H
#define JPT_TERRAIN_MATERIAL_FIXTURE_H

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpt_custom_level.h"
#include "jpt_fs.h"
#include "jpt_level_world.h"
#include "minimap_terrain.h"
#include "jpt_render_seam.h"

enum { TF_NO_CLIP_DISTANCE = -1 };
typedef int (*tf_readback_fn)(void* context, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw,
                              jpt_terrain_draw_t* redraw, uint8_t* pixels);
typedef int (*tf_recreate_fn)(void* context);
static inline void tf_ij_crop(jpt_terrain_draw_t* draw, jpt_terrain_draw_t* redraw, jpt_render_vertex_t fan[4]) {
    draw->projection[1] -= 1536.0f;
    draw->projection[3] -= 240.0f;
    if (redraw && !redraw->fan) {
        redraw->projection[1] -= 1536.0f;
        redraw->projection[3] -= 240.0f;
        return;
    }
    if (!redraw) return;
    if (redraw->count > 4) abort();
    for (unsigned i = 0; i < redraw->count; ++i) {
        fan[i] = redraw->fan[i];
        fan[i].sx -= 1536.0f;
        fan[i].sy -= 240.0f;
    }
    redraw->fan = fan;
}
int tf_terrain_activation(tf_readback_fn readback, void* context, unsigned red_channel, int point_filter,
                          tf_recreate_fn recreate);

/* Two layers over one screen point: a keyed red top layer opaque only at the sampled texel and a solid blue layer
 * below. The top layer's averaged mips are translucent, so sampling its alpha with derivatives reveals blue with
 * distance; its original-texel alpha keeps the point red at every mip. */
typedef struct {
    jpt_terrain_materials_t material;
    uint32_t pixels[2 * 341];
    uint32_t map[2], indices[1024];
    float affine[32];
    uint32_t light[2], uploaded;
    jpt_render_vertex_t fan[4];
} tf_mip_fixture_t;

enum { TF_MIP_SIDE = 16, TF_MIP_LEVELS = 5 };

static inline void tf_mip_fixture_init(tf_mip_fixture_t* f) {
    memset(f, 0, sizeof *f);
    f->pixels[8 * TF_MIP_SIDE + 8] = 0xFFFF0000u;
    f->pixels[256 + 4 * 8 + 4] = 0x3F3F0000u;
    f->pixels[320 + 2 * 4 + 2] = 0x0F0F0000u;
    f->pixels[336 + 1 * 2 + 1] = 0x03030000u;
    for (unsigned i = 341; i < 2 * 341; ++i) f->pixels[i] = 0xFF0000FFu;
    f->map[0] = 0;
    f->map[1] = 2;
    f->indices[0] = 0;
    f->indices[1] = 1;
    for (unsigned t = 0; t < 2; ++t) {
        float* a = f->affine + 16 * t;
        a[0] = 1.0f;
        a[4] = 1.0f;
        a[6] = (float)t;
        a[8] = -64.0f; a[9] = -64.0f;
        a[10] = 128.0f; a[11] = -64.0f;
        a[12] = -64.0f; a[13] = 128.0f;
    }
    f->light[0] = 255;
    jpt_terrain_materials_t* m = &f->material;
    m->serial = 0x5A5Au;
    m->revision = 1;
    m->side = 1;
    m->cell = 1.0f;
    m->bin_side = m->index_rows = 1;
    m->map = f->map;
    m->indices = f->indices;
    m->affine = f->affine;
    m->triangles = 2;
    m->materials = f->pixels;
    m->material_side = TF_MIP_SIDE;
    m->material_levels = TF_MIP_LEVELS;
    m->material_slices = 2;
    m->light = (const uint8_t*)f->light;
    m->uploaded = &f->uploaded;
    m->light_rows[31] = 1.0f;
}

static inline void tf_mip_fixture_fan(tf_mip_fixture_t* f, int use_small_fan) {
    const float x0 = use_small_fan ? 96.0f : 0.0f, y0 = use_small_fan ? 96.0f : 0.0f;
    const float x1 = use_small_fan ? 104.0f : 320.0f, y1 = use_small_fan ? 104.0f : 240.0f;
    const float c = 8.5f / (float)TF_MIP_SIDE, span = 1.0f;
    /* Legacy pixel centres are integers; vs_tl and tl.vert add 0.5 to reach the API pixel centres. */
    const float fx = (100.0f - x0) / (x1 - x0), fy = (100.0f - y0) / (y1 - y0);
    const float u0 = c - fx * span, u1 = u0 + span, v0 = c - fy * span, v1 = v0 + span;
    const float sx[4] = { x0, x1, x1, x0 }, sy[4] = { y0, y0, y1, y1 };
    const float tu[4] = { u0, u1, u1, u0 }, tv[4] = { v0, v0, v1, v1 };
    for (unsigned i = 0; i < 4; ++i) {
        jpt_render_vertex_t v = { sx[i], sy[i], 0.5f, 1.0f, 0xFFFFFFFFu, 0xFF000000u, tu[i], tv[i] };
        f->fan[i] = v;
    }
}

/* One opaque layer, red on the left half and blue on the right, mapped once across the screen: beside its left edge
 * the filter may read the blue opposite edge only when the triangle repeats the texture. */
static inline void tf_edge_fixture_init(tf_mip_fixture_t* f, int repeats) {
    tf_mip_fixture_init(f);
    unsigned at = 0;
    for (unsigned side = TF_MIP_SIDE; side; side >>= 1)
        for (unsigned y = 0; y < side; ++y)
            for (unsigned x = 0; x < side; ++x, ++at) f->pixels[at] = x < side / 2u ? 0xFFFF0000u : 0xFF0000FFu;
    f->affine[7] = repeats ? 0.0f : 3.0f;
    f->map[1] = 1;
    f->material.serial = repeats ? 0x5A5Cu : 0x5A5Bu;
    f->material.triangles = 1;
    for (unsigned i = 0; i < 4; ++i) {
        const float right = i == 1 || i == 2 ? 1.0f : 0.0f, down = i >= 2 ? 1.0f : 0.0f;
        const jpt_render_vertex_t v = { right * 320.0f, down * 240.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0xFF000000u,
                                        right, 0.25f + 0.5f * down };
        f->fan[i] = v;
    }
}

#define TF_IJ_DATA "game/versions/en-116/data/"
static const char* tf_version = "en-116";

static inline int tf_game_file(const char* relative, char* out, size_t cap) {
    const int prefix = snprintf(out, cap, "game/versions/%s/data/", tf_version);
    if ((size_t)prefix >= cap || (size_t)snprintf(out + prefix, cap - (size_t)prefix, "%s", relative) >= cap - (size_t)prefix)
        return 0;
    for (char* p = out + prefix; *p; ++p) *p = (char)tolower((unsigned char)*p);
    return jpt_fs_exists(out);
}

static inline jpt_groff_t* tf_world(int beach, uint8_t** bytes) {
    char problem[128], path[180];
    size_t length;
    snprintf(path, sizeof path, "game/versions/%s/data/%s", tf_version, beach ? "be.GRF" : "ij.GRF");
    *bytes = jpt_level_world_load(path, &length);
    return *bytes ? jpt_groff_open(beach ? "be.GRF" : "ij.GRF", *bytes, length, problem, sizeof problem) : NULL;
}

#endif
