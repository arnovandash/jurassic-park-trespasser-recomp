#ifndef JPT_TERRAIN_FIXTURE_H
#define JPT_TERRAIN_FIXTURE_H

/* STABLE-WORLD-E7B4C9: a terrain patch for the renderers' persistent-buffer terrain path, and the same patch as the
 * guest's terrain batch draws it (sub_005203F0, sub_0055D8B0): pre-transformed vertices computed on the processor. */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "jpt_render_seam.h"
#include "terrain_material_fixture.h"

#define TF_SIDE 8u
#define TF_POINTS ((TF_SIDE + 1u) * (TF_SIDE + 1u))
#define TF_INDICES (TF_SIDE * TF_SIDE * 6u)
#define TF_TEXELS 16u

#define TF_PAGE 64u
static uint32_t tf_whole[TF_PAGE * TF_PAGE * 2], tf_split[TF_PAGE * TF_PAGE * 2], tf_shadow[TF_PAGE * TF_PAGE * 2];

static uint32_t tf_child[TF_PAGE * TF_PAGE / 2];
static unsigned tf_level;

static inline int tf_materials(int beach) {
    const char* file = beach ? "be.GRF" : "ij.GRF";
    const float x = beach ? -1940.0f : -996.0f, y = beach ? -884.0f : 824.0f;
    if (!jpt_fs_exists(beach ? TF_IJ_DATA "be.GRF" : TF_IJ_DATA "ij.GRF") ||
        !jpt_fs_exists(beach ? TF_IJ_DATA "be-130.pid" : TF_IJ_DATA "ij-130.pid") ||
        !jpt_fs_exists(beach ? TF_IJ_DATA "be-130.spz" : TF_IJ_DATA "ij-130.spz")) {
        printf("DATA UNAVAILABLE: %s terrain readback\n", file);
        return -1;
    }
    tf_level = (unsigned)beach;
    uint8_t* bytes = NULL;
    jpt_groff_t* world = tf_world(beach, &bytes);
    jpt_custom_level_set_game(tf_game_file);
    terrain_materials_t* m = terrain_materials_open(file, world, beach ? -2816.0f : -1024.0f,
                                                    beach ? -1792.0f : -512.0f, 2048.0f, 2048.0f);
    jpt_custom_level_set_game(NULL);
    if (world) jpt_groff_close(world);
    free(bytes);
    if (!m) return 0;
    const unsigned half = TF_PAGE / 2;
    const int materials = terrain_materials_render(m, x, y, 4.0f, 4.0f, TF_PAGE, tf_whole);
    int ok = materials > 0 && (beach || materials == 55) && terrain_materials_palette(m);
    for (unsigned q = 0; ok && q < 4; ++q) {
        uint32_t tile[TF_PAGE * TF_PAGE / 4];
        const unsigned col = q & 1u, row = q >> 1;
        ok = terrain_materials_render(m, x + 2.0f * col, y + 2.0f - 2.0f * row, 2.0f, 2.0f, half, tile) == materials;
        if (ok) {
            if (!q) memcpy(tf_child, tile, sizeof tile);
            for (unsigned r = 0; r < half; ++r)
                memcpy(tf_split + (row * half + r) * TF_PAGE + col * half, tile + r * half, half * sizeof *tile);
        }
    }
    terrain_materials_close(m);
    if (!ok) return 0;
    for (unsigned i = 0; i < TF_PAGE * TF_PAGE; ++i) tf_shadow[i] = 0xFF000000u | ((tf_whole[i] >> 2) & 0x003F3F3Fu);
    const unsigned levels = d3dt_mip_count(TF_PAGE, TF_PAGE);
    d3dt_build_mips(tf_whole, TF_PAGE, TF_PAGE, levels, D3DT_ALPHA_OPAQUE);
    d3dt_build_mips(tf_split, TF_PAGE, TF_PAGE, levels, D3DT_ALPHA_OPAQUE);
    d3dt_build_mips(tf_shadow, TF_PAGE, TF_PAGE, levels, D3DT_ALPHA_OPAQUE);
    d3dt_build_mips(tf_child, half, half, levels - 1, D3DT_ALPHA_OPAQUE);
    return !memcmp(tf_whole, tf_split, sizeof tf_whole);
}

static inline jpt_terrain_page_t tf_page(unsigned step) {
    jpt_terrain_page_t page = { 3, 7, 1, TF_PAGE, d3dt_mip_count(TF_PAGE, TF_PAGE), tf_whole };
    if (step == 1) page.slot = 4, page.bgra = tf_split;
    if (step == 2) page.region = 8, page.bgra = tf_shadow;
    if (step == 3) page.revision = 2;
    if (step == 4) page.levels = 0;
    if (step == 5) {
        page.slot = 5;
        page.side /= 2;
        --page.levels;
        page.bgra = tf_child;
    }
    page.region += 10u * tf_level;
    return page;
}

typedef int (*tf_frame_fn)(void*, const jpt_render_vertex_t*, const jpt_terrain_page_t*, uint8_t*);

/* The retail near-plane fixture, with a second depth scale to intersect the harness wall. */
static inline void tf_clipped_fan(jpt_render_vertex_t* fan, unsigned view) {
    const float near_y = 1.0f / 32, eye_x = view ? 584.0f : 572.0f;
    const float shift = view == 2 ? 4.0f : 0.0f;
    const float cut = 1040.0f + shift;
    const float x[] = { 584 - (cut - 1024) / 4, 576, 592, 584 + (cut - 1024) / 4 };
    for (unsigned i = 0; i < 4; ++i) {
        const float y = i == 0 || i == 3 ? cut : 1056.0f;
        const float forward = (y - 1024 - shift) / 256 - near_y;
        const float rhw = (view ? .0125f : 1.0f / 1024) / forward;
        const jpt_render_vertex_t v = { 160 + (x[i] - eye_x) * .25f / forward,
            120 - ((y - 1024 - shift) / 512 - 1.5f * near_y) * 128 / forward,
            rhw, rhw, 0xFFFFFFFFu, (240u - i * 8u) << 24, (x[i] - 568) / 64, (1064 - y) / 64 };
        fan[i] = v;
    }
}

static inline int tf_fan_pixels(tf_frame_fn frame, void* ctx) {
    static uint8_t wall[320 * 240 * 4], guest[sizeof wall], parent[sizeof wall], child[sizeof wall], first[sizeof wall];
    const unsigned views[] = { 0, 1, 2, 1, 0 };
    const jpt_terrain_page_t whole = tf_page(0), split = tf_page(5), missing = tf_page(4);
    if (!frame(ctx, NULL, NULL, wall)) return 0;
    for (unsigned step = 0; step < sizeof views / sizeof *views; ++step) {
        jpt_render_vertex_t fan[4];
        tf_clipped_fan(fan, views[step]);
        if (!frame(ctx, fan, NULL, guest) || !frame(ctx, fan, &whole, parent) ||
            !frame(ctx, fan, &missing, child) || memcmp(guest, child, sizeof guest)) return 0;
        unsigned covered = 0;
        for (unsigned i = 0; i < sizeof wall; i += 4) {
            const int visible = memcmp(guest + i, wall + i, 3) != 0;
            if (visible != (memcmp(parent + i, wall + i, 3) != 0)) return 0;
            covered += (unsigned)visible;
        }
        if (covered < 500) return 0;
        for (unsigned i = 0; i < 4; ++i) {
            fan[i].tu *= 2;
            fan[i].tv *= 2;
        }
        if (!frame(ctx, fan, &split, child) || memcmp(parent, child, sizeof parent)) return 0;
        if (!step) memcpy(first, parent, sizeof first);
        if (step == 4 && memcmp(first, parent, sizeof first)) return 0;
    }
    return 1;
}

typedef jpt_render_vertex_t tf_vertex_t;

typedef struct {
    float points[TF_POINTS * 3u];
    uint32_t indices[TF_INDICES];
    uint16_t indices16[TF_INDICES];
    float fog_table[1024];
    float fog_params[4];
    uint16_t texels[TF_TEXELS * TF_TEXELS]; /* RGB565, every texel its own colour */
    jpt_terrain_mesh_t mesh;
    jpt_terrain_draw_t draw;
    jpt_terrain_fog_t fog;
} terrain_fixture_t;

/* Heights differ by serial, as the terrain of another level does. */
static inline void tf_init(terrain_fixture_t* f, uint32_t serial) {
    static const float transform[12] = { .06f, .008f, 0, .004f, .08f, 0, 0, 0, .05f, -.24f, .2f, -.12f };
    const float saturated = 1.0f;
    memset(f, 0, sizeof *f);
    for (uint32_t y = 0; y <= TF_SIDE; y++)
        for (uint32_t x = 0; x <= TF_SIDE; x++) {
            float* p = f->points + 3u * (y * (TF_SIDE + 1u) + x);
            p[0] = (float)x;
            p[1] = (float)y;
            p[2] = .5f + .5f * sinf((float)x * .9f + (float)serial) * cosf((float)y * .7f);
        }
    for (uint32_t y = 0, n = 0; y < TF_SIDE; y++)
        for (uint32_t x = 0; x < TF_SIDE; x++) {
            const uint32_t a = y * (TF_SIDE + 1u) + x, b = a + 1u, c = a + TF_SIDE + 1u, d = c + 1u;
            const uint32_t quad[6] = { a, b, d, a, d, c };
            for (unsigned k = 0; k < 6; k++, n++) f->indices16[n] = (uint16_t)(f->indices[n] = quad[k]);
        }
    for (unsigned i = 0; i < 1024; i++) f->fog_table[i] = (float)i / 1023.0f;
    f->fog_params[0] = 1.25f;
    f->fog_params[1] = 1.0f;
    memcpy(&f->fog_params[2], &saturated, 4);
    f->fog_params[3] = 255.0f;
    for (unsigned i = 0; i < TF_TEXELS * TF_TEXELS; i++)
        f->texels[i] = (uint16_t)(((i * 7u) & 31u) << 11 | ((i * 13u) & 63u) << 5 | ((i * 3u + 9u) & 31u));
    f->mesh.serial = serial;
    f->mesh.points = f->points;
    f->mesh.point_count = TF_POINTS;
    f->mesh.indices = f->indices;
    f->mesh.index_count = TF_INDICES;
    memcpy(f->draw.transform, transform, sizeof transform);
    f->draw.projection[0] = 120.0f;
    f->draw.projection[1] = 160.0f;
    f->draw.projection[2] = -120.0f;
    f->draw.projection[3] = 120.0f;
    f->draw.projection[4] = .1f;
    f->draw.depth_cap = .99f;
    f->draw.near_y = .05f;
    f->draw.far_y = 2.0f;
    f->draw.uv[0] = f->draw.uv[2] = 1.0f / (float)TF_SIDE;
    f->draw.scale_x = f->draw.scale_y = 1.0f;
    f->draw.fog_slot = 0;
    f->draw.serial = serial;
    f->draw.count = TF_INDICES;
    f->fog.tables = f->fog_table;
    f->fog.params = f->fog_params;
    f->fog.count = 1;
}

/* The guest's fog alpha at camera depth y: table at y * 1024, interpolated, then the factor's byte. */
static inline uint32_t tf_fog_alpha(const terrain_fixture_t* f, float y) {
    float at = y * 1024.0f, value, factor;
    uint32_t i = at > 0 ? (uint32_t)at : 0u, bits, saturated;
    if (f->draw.fog_slot == JPT_TERRAIN_NO_FOG) return 255u;
    value = f->fog_table[1023];
    if (i < 1023u) value = (f->fog_table[i + 1u] - f->fog_table[i]) * (at - (float)i) + f->fog_table[i];
    factor = f->fog_params[0] - value * f->fog_params[1];
    memcpy(&bits, &factor, 4);
    memcpy(&saturated, &f->fog_params[2], 4);
    if (bits & 0x80000000u) return 0u;
    if (bits >= saturated) return 255u;
    return (uint32_t)(factor * f->fog_params[3]);
}

/* A point as the guest's terrain batch stores it, in the guest's pixels. */
static inline tf_vertex_t tf_vertex(const terrain_fixture_t* f, uint32_t point) {
    const float* m = f->draw.transform;
    const float* q = f->points + 3u * point;
    const float x = m[0] * q[0] + m[3] * q[1] + m[6] * q[2] + m[9];
    const float y = m[1] * q[0] + m[4] * q[1] + m[7] * q[2] + m[10];
    const float z = m[2] * q[0] + m[5] * q[1] + m[8] * q[2] + m[11];
    const float* p = f->draw.projection;
    tf_vertex_t v;
    v.sx = x / y * p[0] + p[1] + f->draw.offset[0];
    v.sy = z / y * p[2] + p[3] + f->draw.offset[1];
    v.rhw = p[4] / y;
    v.sz = v.rhw < f->draw.depth_cap ? v.rhw : f->draw.depth_cap;
    v.diffuse = 0xFFFFFFFFu;
    v.specular = tf_fog_alpha(f, y) << 24;
    v.tu = q[0] * f->draw.uv[0] + f->draw.uv[1];
    v.tv = q[1] * f->draw.uv[2] + f->draw.uv[3];
    return v;
}

typedef struct {
    jpt_render_vertex_t fan[128];
    jpt_terrain_materials_t material;
} tf_material_fan_t;

static inline void tf_material_fan(tf_material_fan_t* fixture, unsigned count) {
    static const uint32_t map[] = { 0, 1 }, indices[1024] = { 0 };
    static const uint8_t light[] = { 255, 0 };
    static const float affine[] = { .04f, 0, 0, 0, .04f, 0, 0, 0, 0, 0, 128, 0, 0, 128, 0, 0 };
    static const uint32_t pixels[] = { 0xFFF09050u, 0xFF4060C0u, 0xFFA0D080u, 0xFFB06020u, 0xFF9C986Cu };
    memset(fixture, 0, sizeof *fixture);
    jpt_terrain_materials_t* m = &fixture->material;
    m->serial = 0x21419u;
    m->revision = 1;
    m->side = 1;
    m->cell = 64.0f;
    m->map = map;
    m->indices = indices;
    m->bin_side = m->index_rows = 1;
    m->affine = affine;
    m->triangles = 1;
    m->light = light;
    m->light_rows[31] = 1.0f;
    m->materials = pixels;
    m->material_side = m->material_levels = 2;
    m->material_slices = 1;
    for (unsigned i = 0; i < count; ++i) {
        const float angle = (float)i * 6.2831853f / (float)count;
        const float x = cosf(angle), y = sinf(angle);
        const float rhw = .43f + .13f * x + .07f * y;
        const jpt_render_vertex_t v = { 146.0f + x * 115.0f, 120.0f + y * 96.0f, rhw, rhw, 0xFFFFFFFFu,
            (uint32_t)(192.0f + 56.0f * y) << 24, 25.0f + 19.0f * x, 25.0f + 19.0f * y };
        fixture->fan[i] = v;
    }
}

static inline void tf_triangle(const terrain_fixture_t* f, unsigned first, jpt_render_vertex_t fan[3]) {
    for (unsigned i = 0; i < 3; ++i) fan[i] = tf_vertex(f, f->indices[first + i]);
}

/* Pixels of two BGRA or RGBA pictures that differ by more than tolerance in a channel, and pixels other than clear. */
static inline void tf_compare(const uint8_t* a, const uint8_t* b, uint32_t pixels, uint32_t clear_rgb, int tolerance,
                       uint32_t* different, uint32_t* covered_a, uint32_t* covered_b) {
    *different = *covered_a = *covered_b = 0;
    for (uint32_t i = 0; i < pixels; i++) {
        const uint8_t *pa = a + 4u * i, *pb = b + 4u * i;
        int differs = 0;
        for (int c = 0; c < 3; c++) differs |= abs((int)pa[c] - (int)pb[c]) > tolerance;
        *different += (uint32_t)differs;
        *covered_a += ((uint32_t)pa[0] | (uint32_t)pa[1] << 8 | (uint32_t)pa[2] << 16) != clear_rgb;
        *covered_b += ((uint32_t)pb[0] | (uint32_t)pb[1] << 8 | (uint32_t)pb[2] << 16) != clear_rgb;
    }
}

static inline int tf_same_fan_pixels(const uint8_t* fan, const uint8_t* triangles) {
    uint32_t different, cover_fan, cover_triangles;
    const uint32_t clear = (uint32_t)fan[0] | (uint32_t)fan[1] << 8 | (uint32_t)fan[2] << 16;
    tf_compare(fan, triangles, 320u * 240u, clear, 2, &different, &cover_fan, &cover_triangles);
    return cover_fan == cover_triangles && cover_fan > 5000u && different == 0;
}

#endif
