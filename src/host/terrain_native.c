#include "terrain_native.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "abi/static_assert.h"
#include "ddraw/d3d_translate.h"

#define TN_MATERIAL_BUDGET (32u << 20)
#define TN_MATERIAL_SIDE_MAX 512u
#define TN_MATERIAL_SIDE_MIN 64u
#define TN_GRID_SIDE_MAX 2048u
#define TN_GRID_SIDE_MIN 128u
#define TN_GRID_TEXELS_MOST (5u << 20)
#define TN_BIN_SIDE 256u
#define TN_ROW 1024u
#define TN_LIGHT_UNSET 0xFFu
#define TN_MOVING_TILE 32u
#define TN_MOVING_SIDE (TN_GRID_SIDE_MAX / TN_MOVING_TILE)
#define TN_TILE_SLACK (1.0 / 1024.0)
#define TN_TRIANGLE_TABLE_MOST 16384u /* the triangle map is one texture: its height is the largest side D3D11 allows */

typedef struct {
    float ux, uy, uc, vx, vy, vc;
    float slot;  /* the material's slice, negative when the triangle is unusable */
    float flags; /* 1: u stays inside tile[0]; 2: v inside tile[1]; a clear bit repeats */
    float xy[6], tile[2];
} tn_affine_t;

JPT_STATIC_ASSERT(sizeof(float) == 4 && sizeof(tn_affine_t) == 64 &&
                  offsetof(tn_affine_t, slot) == 24 && offsetof(tn_affine_t, xy) == 32 &&
                  offsetof(tn_affine_t, tile) == 56, terrain_affine_rgba32f_layout);

struct terrain_native {
    terrain_native_source_t source;
    uint32_t* map;
    uint32_t* indices;
    uint8_t* light;
    uint8_t* baseline;
    uint8_t* seen;
    tn_affine_t* affine;
    uint32_t* materials;
    uint32_t* base;
    uint32_t material_side, material_levels, material_slices;
    uint32_t base_side, base_levels;
    uint32_t side, revision;
    float texels_per_metre;
    int frozen, lit, generated, reserved;
    int32_t qx0, qy0, qsize;
    uint32_t dirty_x0, dirty_y0, dirty_x1, dirty_y1;
    uint32_t base_texels;
    unsigned long long light_updates;
    uint32_t uploaded;
    uint32_t moving;
    uint16_t moving_texels[TN_MOVING_SIDE * TN_MOVING_SIDE]; /* texels a moving shadow still darkens, by tile */
    jpt_terrain_materials_t view;
};

void host_log(const char* tag, const char* fmt, ...);

static uint32_t next_side(uint32_t wanted) {
    uint32_t side = TN_GRID_SIDE_MIN;
    while (side < wanted && side < TN_GRID_SIDE_MAX) side <<= 1u;
    return side;
}

static uint32_t grid_index(const terrain_native_t* n, uint32_t x, uint32_t y) { return y * n->side + x; }

static int material_opaque(const terrain_native_texture_t* t, float u, float v) {
    if (!isfinite(u) || !isfinite(v)) return 0;
    const unsigned x = (unsigned)((u - floor((double)u)) * t->width);
    const unsigned y = (unsigned)((v - floor((double)v)) * t->height);
    if (x >= t->width || y >= t->height) return 0;
    return t->pixels[((size_t)y * t->width + (size_t)x) * 4u + 3u] >= 128u;
}

/* A material's original pixels at the array's side, and their mip chain in the array's prepared form. */
static void material_chain(const terrain_native_texture_t* t, uint32_t side, uint32_t levels, uint32_t* chain) {
    for (uint32_t y = 0; y < side; ++y) {
        const uint32_t y0 = (uint32_t)((uint64_t)y * t->height / side);
        const uint32_t y1 = (uint32_t)(((uint64_t)y + 1u) * t->height / side);
        for (uint32_t x = 0; x < side; ++x) {
            const uint32_t x0 = (uint32_t)((uint64_t)x * t->width / side);
            const uint32_t x1 = (uint32_t)(((uint64_t)x + 1u) * t->width / side);
            uint64_t r = 0, g = 0, b = 0, alpha = 0, count = 0;
            for (uint32_t sy = y0; sy < (y1 > y0 ? y1 : y0 + 1u); ++sy)
                for (uint32_t sx = x0; sx < (x1 > x0 ? x1 : x0 + 1u); ++sx) {
                    const uint8_t* p = t->pixels + ((size_t)sy * t->width + (size_t)sx) * 4u;
                    r += p[0] * p[3];
                    g += p[1] * p[3];
                    b += p[2] * p[3];
                    alpha += p[3];
                    ++count;
                }
            chain[(size_t)y * side + x] = alpha ? (uint32_t)(((alpha / count) << 24) | ((r / alpha) << 16) |
                                                          ((g / alpha) << 8) | (b / alpha)) : 0;
        }
    }
    d3dt_build_mips(chain, side, side, levels, t->transparent ? D3DT_ALPHA_BLENDED : D3DT_ALPHA_OPAQUE);
    /* Premultiply after the alpha-weighted mip filter, before hardware interpolation. */
    if (t->transparent) {
        const size_t count = d3dt_mip_chain_texels(side, side, levels);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t c = chain[i], a = c >> 24;
            chain[i] = (a << 24) | (((((c >> 16) & 255u) * a + 127u) / 255u) << 16) |
                       (((((c >> 8) & 255u) * a + 127u) / 255u) << 8) | ((c & 255u) * a + 127u) / 255u;
        }
    }
}

static int material_array(terrain_native_t* n, const int* used, unsigned textures) {
    uint32_t native_side = 0, side, levels, budget_side;
    const uint32_t slices = (uint32_t)textures;
    if (!slices) return 0;
    for (unsigned i = 0; i < textures; ++i) {
        const terrain_native_texture_t* t = &n->source.textures[used[i]];
        if (t->width > native_side) native_side = t->width;
        if (t->height > native_side) native_side = t->height;
    }
    side = native_side < TN_MATERIAL_SIDE_MAX ? native_side : TN_MATERIAL_SIDE_MAX;
    if (side < TN_MATERIAL_SIDE_MIN) side = TN_MATERIAL_SIDE_MIN;
    budget_side = side;
    while (budget_side > TN_MATERIAL_SIDE_MIN &&
           (uint64_t)slices * d3dt_mip_chain_texels(budget_side, budget_side, d3dt_mip_count(budget_side, budget_side)) * 4u >
               TN_MATERIAL_BUDGET)
        budget_side >>= 1u;
    side = budget_side;
    levels = d3dt_mip_count(side, side);
    n->materials = (uint32_t*)calloc((size_t)slices * d3dt_mip_chain_texels(side, side, levels), sizeof *n->materials);
    if (!n->materials) return 0;
    for (uint32_t i = 0; i < slices; ++i)
        material_chain(&n->source.textures[used[i]], side, levels,
                       n->materials + (size_t)i * d3dt_mip_chain_texels(side, side, levels));
    n->material_side = side;
    n->material_levels = levels;
    n->material_slices = slices;
    return 1;
}

static int base_array(terrain_native_t* n) {
    const terrain_native_texture_t* t;
    uint32_t side, levels;
    if (n->source.base == UINT32_MAX || n->source.base >= n->source.texture_count) return 1;
    t = &n->source.textures[n->source.base];
    side = t->width > t->height ? t->width : t->height;
    if (side > TN_MATERIAL_SIDE_MAX) side = TN_MATERIAL_SIDE_MAX;
    if (side < TN_MATERIAL_SIDE_MIN) side = TN_MATERIAL_SIDE_MIN;
    levels = d3dt_mip_count(side, side);
    n->base = (uint32_t*)calloc(d3dt_mip_chain_texels(side, side, levels), sizeof *n->base);
    if (!n->base) return 0;
    material_chain(t, side, levels, n->base);
    n->base_side = side;
    n->base_levels = levels;
    return 1;
}

static uint32_t bin_of(double p, int32_t origin, int32_t size) {
    return (uint32_t)fmin(TN_BIN_SIDE - 1u, fmax(0, floor((p - origin) * TN_BIN_SIDE / size)));
}

static int covers(const tn_affine_t* a, float x, float y) {
    for (unsigned i = 0; i < 6; i += 2) {
        const unsigned j = (i + 2) % 6;
        const float dx = a->xy[j] - a->xy[i], dy = a->xy[j + 1] - a->xy[i + 1];
        const float edge = dx * (y - a->xy[i + 1]) - dy * (x - a->xy[i]);
        if (edge < 0 || (edge == 0 && (dy < 0 || (dy == 0 && dx < 0)))) return 0;
    }
    return 1;
}

static int index_triangles(terrain_native_t* n) {
    const uint32_t stride = TN_BIN_SIDE + 1u;
    uint32_t total = 0;
    n->map = (uint32_t*)calloc(TN_BIN_SIDE * stride, sizeof *n->map);
    if (!n->map) return 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = n->source.triangle_count; i-- > 0;) {
            const tn_affine_t* a = &n->affine[i];
            if (a->slot < 0) continue;
            const float* p = a->xy;
            const double x0 = fmin(p[0], fmin(p[2], p[4])), x1 = fmax(p[0], fmax(p[2], p[4]));
            const double y0 = fmin(p[1], fmin(p[3], p[5])), y1 = fmax(p[1], fmax(p[3], p[5]));
            if (x1 <= n->qx0 || y1 <= n->qy0 || x0 >= (double)n->qx0 + n->qsize || y0 >= (double)n->qy0 + n->qsize)
                continue;
            const uint32_t left = bin_of(x0, n->qx0, n->qsize), right = bin_of(x1, n->qx0, n->qsize);
            const uint32_t top = bin_of(y0, n->qy0, n->qsize), bottom = bin_of(y1, n->qy0, n->qsize);
            for (uint32_t y = top; y <= bottom; ++y)
                for (uint32_t x = left; x <= right; ++x) {
                    uint32_t* end = &n->map[y * stride + x];
                    if (pass) n->indices[--*end] = i;
                    else {
                        if (++total > TN_ROW * TN_TRIANGLE_TABLE_MOST) return 0;
                        ++*end;
                    }
                }
        }
        if (pass) break;
        if (!total) return 0;
        n->view.bin_side = TN_BIN_SIDE;
        n->view.index_rows = (total + TN_ROW - 1u) / TN_ROW;
        n->indices = (uint32_t*)calloc(n->view.index_rows * TN_ROW, sizeof *n->indices);
        if (!n->indices) return 0;
        uint32_t offset = 0;
        for (uint32_t i = 0; i < TN_BIN_SIDE * stride; ++i) {
            offset += n->map[i];
            n->map[i] = offset;
        }
    }
    /* Report actual centre samples reaching the base, independently of bin occupancy. */
    for (uint32_t row = 0; row < n->side; ++row) {
        const float y = (float)(n->qy0 + (row + 0.5) * n->qsize / n->side);
        for (uint32_t col = 0; col < n->side; ++col) {
            const float x = (float)(n->qx0 + (col + 0.5) * n->qsize / n->side);
            const uint32_t bin = bin_of(y, n->qy0, n->qsize) * stride + bin_of(x, n->qx0, n->qsize);
            uint32_t k = n->map[bin];
            for (; k < n->map[bin + 1]; ++k) {
                const uint32_t id = n->indices[k];
                const tn_affine_t* a = &n->affine[id];
                if (covers(a, x, y) && material_opaque(&n->source.textures[n->source.triangles[id].texture],
                                                      a->ux * x + a->uy * y + a->uc, a->vx * x + a->vy * y + a->vc)) break;
            }
            if (k == n->map[bin + 1]) ++n->base_texels;
        }
    }
    return 1;
}

static int one_tile(const double uv[3], float* tile) {
    const double first = floor(fmin(uv[0], fmin(uv[1], uv[2])) + TN_TILE_SLACK);
    *tile = (float)first;
    return fmax(uv[0], fmax(uv[1], uv[2])) <= first + 1.0 + TN_TILE_SLACK;
}

static int rasterize(terrain_native_t* n, const jpt_wtd_info_t* mapping) {
    const float* w2q = mapping->world_to_quad;
    const uint32_t triangles = n->source.triangle_count;
    uint32_t* slot_of = NULL;
    int* used = NULL;
    unsigned used_count = 0;
    int ok = 0;
    n->affine = (tn_affine_t*)calloc(triangles, sizeof *n->affine);
    slot_of = (uint32_t*)calloc(n->source.texture_count ? n->source.texture_count : 1u, sizeof *slot_of);
    used = (int*)calloc(n->source.texture_count ? n->source.texture_count : 1u, sizeof *used);
    if (!n->affine || !slot_of || !used) goto done;
    for (unsigned i = 0; i < n->source.texture_count; ++i) slot_of[i] = UINT32_MAX;
    /* Only the textures the triangles or the base use take a slice. */
    for (unsigned t = 0; t < n->source.texture_count; ++t) {
        int used_by = t == n->source.base;
        for (uint32_t i = 0; !used_by && i < triangles; ++i) used_by = n->source.triangles[i].texture == t;
        if (!used_by) continue;
        slot_of[t] = (uint32_t)used_count;
        used[used_count++] = (int)t;
    }
    if (!material_array(n, used, used_count) || !base_array(n)) goto done;
    for (uint32_t i = 0; i < triangles; ++i)
        n->affine[i].slot = -1.0f;
    for (uint32_t i = 0; i < triangles; ++i) {
        const terrain_native_triangle_t* t = &n->source.triangles[i];
        tn_affine_t* a = &n->affine[i];
        double x[3], y[3], u[3], v[3], d;
        for (int k = 0; k < 3; ++k) {
            x[k] = (double)t->x[k] * (double)w2q[0] + (double)w2q[1];
            y[k] = (double)t->y[k] * (double)w2q[2] + (double)w2q[3];
            u[k] = t->u[k];
            v[k] = t->v[k];
        }
        d = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (!isfinite(d) || fabs(d) < 1e-9 || slot_of[t->texture] == UINT32_MAX) continue;
        a->ux = (float)(((u[1] - u[0]) * (y[2] - y[0]) - (u[2] - u[0]) * (y[1] - y[0])) / d);
        a->uy = (float)(((x[1] - x[0]) * (u[2] - u[0]) - (x[2] - x[0]) * (u[1] - u[0])) / d);
        a->uc = (float)(u[0] - a->ux * x[0] - a->uy * y[0]);
        a->vx = (float)(((v[1] - v[0]) * (y[2] - y[0]) - (v[2] - v[0]) * (y[1] - y[0])) / d);
        a->vy = (float)(((x[1] - x[0]) * (v[2] - v[0]) - (x[2] - x[0]) * (v[1] - v[0])) / d);
        a->vc = (float)(v[0] - a->vx * x[0] - a->vy * y[0]);
        a->slot = (float)slot_of[t->texture];
        a->flags = (float)((one_tile(u, &a->tile[0]) ? 1 : 0) | (one_tile(v, &a->tile[1]) ? 2 : 0));
        for (unsigned k = 0; k < 3; ++k) {
            const unsigned j = d > 0 ? k : 2u - k;
            a->xy[2 * k] = (float)x[j];
            a->xy[2 * k + 1] = (float)y[j];
        }
        if (!isfinite(a->ux) || !isfinite(a->uy) || !isfinite(a->uc) || !isfinite(a->vx) || !isfinite(a->vy) ||
            !isfinite(a->vc))
            memset(a, 0, sizeof *a), a->slot = -1.0f;
    }
    ok = index_triangles(n);
done:
    free(slot_of);
    free(used);
    return ok;
}

terrain_native_t* terrain_native_open(const terrain_native_source_t* source, const jpt_wtd_info_t* mapping, uint32_t serial) {
    terrain_native_t* n;
    uint32_t wanted, side;
    double span;
    if (!source || !mapping || !source->textures || !source->texture_count || !source->triangles ||
        !source->triangle_count || source->triangle_count > JPT_TERRAIN_TRIANGLES_MAX || mapping->quad_size < 2)
        return NULL;
    if (source->triangle_count > TN_TRIANGLE_TABLE_MOST) {
        host_log("terrain", "the ground has %u material triangles, more than the %u a level's map holds; the game's own "
                 "terrain is drawn", source->triangle_count, TN_TRIANGLE_TABLE_MOST);
        return NULL;
    }
    for (unsigned k = 0; k < 4; ++k)
        if (!isfinite(mapping->quad_to_world[k]) || !isfinite(mapping->world_to_quad[k])) return NULL;
    if (!(mapping->quad_to_world[0] > 0.0f) || !(mapping->quad_to_world[2] > 0.0f) ||
        !(mapping->world_to_quad[0] > 0.0f) || !(mapping->world_to_quad[2] > 0.0f) ||
        !isfinite(mapping->world_w) || !(mapping->world_w > 0.0f) || !isfinite(mapping->world_h) ||
        !(mapping->world_h > 0.0f))
        return NULL;
    for (unsigned i = 0; i < source->triangle_count; ++i)
        if (source->triangles[i].texture >= source->texture_count) return NULL;
    n = (terrain_native_t*)calloc(1, sizeof *n);
    if (!n) return NULL;
    n->source = *source;
    n->qx0 = mapping->quad_x0;
    n->qy0 = mapping->quad_y0;
    n->qsize = mapping->quad_size;
    n->revision = 1;
    /* A texel a metre where the square allows it, inside the grid's budget. */
    span = (double)n->qsize * (double)mapping->quad_to_world[0];
    wanted = span >= TN_GRID_SIDE_MAX ? TN_GRID_SIDE_MAX : span > 1.0 ? (uint32_t)(span + 0.5) : 1u;
    side = next_side(wanted);
    while (side > TN_GRID_SIDE_MIN && (uint64_t)side * side > TN_GRID_TEXELS_MOST) side >>= 1u;
    n->side = side;
    n->texels_per_metre = (float)(side / span);
    n->light = (uint8_t*)calloc((size_t)side * side, 2u);
    n->baseline = (uint8_t*)malloc((size_t)side * side);
    n->seen = (uint8_t*)calloc((size_t)side * side, 1);
    if (!n->light || !n->baseline || !n->seen) {
        terrain_native_close(n);
        return NULL;
    }
    for (size_t i = 0; i < (size_t)side * side; ++i) n->light[2u * i] = 255;
    memset(n->baseline, TN_LIGHT_UNSET, (size_t)side * side);
    n->dirty_x0 = n->dirty_y0 = UINT32_MAX;
    n->dirty_x1 = n->dirty_y1 = 0;
    n->light_updates = 0;
    if (!rasterize(n, mapping)) {
        terrain_native_close(n);
        return NULL;
    }
    n->source.textures = NULL;
    n->source.triangles = NULL;
    n->view.serial = serial;
    n->view.revision = n->revision;
    n->view.side = n->side;
    n->view.min_x = (float)n->qx0;
    n->view.min_y = (float)n->qy0;
    n->view.cell = (float)n->qsize / (float)n->side;
    n->view.base_uv[0] = mapping->quad_to_world[0] / mapping->world_w;
    n->view.base_uv[1] = (mapping->quad_to_world[1] - mapping->world_x0) / mapping->world_w;
    n->view.base_uv[2] = mapping->quad_to_world[2] / mapping->world_h;
    n->view.base_uv[3] = (mapping->quad_to_world[3] - mapping->world_y0) / mapping->world_h;
    n->view.map = n->map;
    n->view.indices = n->indices;
    n->view.affine = (const float*)(const void*)n->affine;
    n->view.triangles = n->source.triangle_count;
    n->view.materials = n->materials;
    n->view.material_side = n->material_side;
    n->view.material_levels = n->material_levels;
    n->view.material_slices = n->material_slices;
    n->view.base = n->base;
    n->view.base_side = n->base_side;
    n->view.base_levels = n->base_levels;
    n->view.light = n->light;
    n->view.uploaded = &n->uploaded;
    for (unsigned i = 0; i < 32; ++i) n->view.light_rows[i] = 1.0f;
    return n;
}

void terrain_native_close(terrain_native_t* n) {
    if (!n) return;
    free(n->map);
    free(n->indices);
    free(n->light);
    free(n->baseline);
    free(n->seen);
    free(n->affine);
    free(n->materials);
    free(n->base);
    free(n);
}

const jpt_terrain_materials_t* terrain_native_view(terrain_native_t* n) { return n ? &n->view : NULL; }

void terrain_native_light_rows(terrain_native_t* n, const uint32_t* clut, unsigned rows) {
    uint64_t lit = 0;
    if (!n || !clut || rows < 2u || rows > 32u) return;
    for (unsigned i = 0; i < 256u; ++i) {
        const uint32_t c = clut[(rows - 1u) * 256u + i];
        lit += ((c >> 16) & 255u) + ((c >> 8) & 255u) + (c & 255u);
    }
    if (!lit) lit = 1;
    for (unsigned r = 0; r < 32u; ++r) {
        uint64_t sum = 0;
        const unsigned row = r < rows ? r : rows - 1u;
        for (unsigned i = 0; i < 256u; ++i) {
            const uint32_t c = clut[row * 256u + i];
            sum += ((c >> 16) & 255u) + ((c >> 8) & 255u) + (c & 255u);
        }
        n->view.light_rows[r] = (float)((double)sum / (double)lit);
        if (n->view.light_rows[r] > 1.0f) n->view.light_rows[r] = 1.0f;
    }
    n->revision++;
    n->view.revision = n->revision;
}

static void mark_dirty(terrain_native_t* n, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (n->uploaded == n->revision || n->dirty_x0 == UINT32_MAX) {
        n->dirty_x0 = x0;
        n->dirty_y0 = y0;
        n->dirty_x1 = x1;
        n->dirty_y1 = y1;
    } else {
        if (x0 < n->dirty_x0) n->dirty_x0 = x0;
        if (y0 < n->dirty_y0) n->dirty_y0 = y0;
        if (x1 > n->dirty_x1) n->dirty_x1 = x1;
        if (y1 > n->dirty_y1) n->dirty_y1 = y1;
    }
    n->view.dirty[0] = n->dirty_x0;
    n->view.dirty[1] = n->dirty_y0;
    n->view.dirty[2] = n->dirty_x1;
    n->view.dirty[3] = n->dirty_y1;
}

int terrain_native_static(terrain_native_t* n, const jpt_wtd_mesh_t* mesh, const float* levels, int reserved) {
    if (!n || n->frozen || !mesh || !levels || !mesh->index_count || mesh->index_count % 3u) return 0;
    const uint32_t count = n->side * n->side;
    uint8_t* grid = (uint8_t*)malloc(count);
    if (!grid) return 0;
    memset(grid, TN_LIGHT_UNSET, count);
    const double step = (double)n->qsize / n->side;
    for (uint32_t k = 0; k < mesh->index_count; k += 3) {
        const uint32_t* ids = mesh->indices + k;
        if (ids[0] >= mesh->point_count || ids[1] >= mesh->point_count || ids[2] >= mesh->point_count) goto fail;
        const jpt_wtd_quad_t *a = mesh->quad + ids[0], *b = mesh->quad + ids[1], *c = mesh->quad + ids[2];
        const double bx = b->x - a->x, by = b->y - a->y, cx = c->x - a->x, cy = c->y - a->y;
        const double area = bx * cy - by * cx;
        if (area <= 0) goto fail;
        const int x0 = (int)fmax(0, ceil((fmin(a->x, fmin(b->x, c->x)) - n->qx0) / step - .5));
        const int x1 = (int)fmin(n->side - 1, floor((fmax(a->x, fmax(b->x, c->x)) - n->qx0) / step - .5));
        const int y0 = (int)fmax(0, ceil((fmin(a->y, fmin(b->y, c->y)) - n->qy0) / step - .5));
        const int y1 = (int)fmin(n->side - 1, floor((fmax(a->y, fmax(b->y, c->y)) - n->qy0) / step - .5));
        for (int y = y0; y <= y1; ++y) {
            const double dy = n->qy0 + (y + .5) * step - a->y;
            for (int x = x0; x <= x1; ++x) {
                const double dx = n->qx0 + (x + .5) * step - a->x;
                const double u = dx * cy - dy * cx, v = bx * dy - by * dx;
                if (u < 0 || v < 0 || u + v > area) continue;
                const double row = ((area - u - v) * levels[ids[0]] + u * levels[ids[1]] + v * levels[ids[2]]) / area;
                if (!(row >= 0 && row < 32)) goto fail;
                grid[grid_index(n, (uint32_t)x, (uint32_t)y)] = (uint8_t)row;
            }
        }
    }
    if (memchr(grid, TN_LIGHT_UNSET, count)) goto fail;
    for (uint32_t i = 0; i < count; ++i) {
        n->light[2u * i] = (uint8_t)(grid[i] * 255u / 31u);
        n->light[2u * i + 1u] = 0;
    }
    free(grid);
    n->moving = 0;
    memset(n->moving_texels, 0, sizeof n->moving_texels);
    n->generated = n->lit = 1;
    n->reserved = reserved;
    n->view.revision = ++n->revision;
    mark_dirty(n, 0, 0, n->side, n->side);
    return 1;
fail:
    free(grid);
    return 0;
}

static uint16_t* moving_tile(terrain_native_t* n, uint32_t x, uint32_t y) {
    return &n->moving_texels[y / TN_MOVING_TILE * TN_MOVING_SIDE + x / TN_MOVING_TILE];
}

int terrain_native_moving(const terrain_native_t* n, int x0, int y0, int size) {
    int64_t c0, c1, r0, r1;
    if (!n || !n->moving || size <= 0) return 0;
    c0 = ((int64_t)x0 - n->qx0) * n->side / n->qsize;
    r0 = ((int64_t)y0 - n->qy0) * n->side / n->qsize;
    c1 = ((int64_t)x0 + size - n->qx0) * n->side / n->qsize;
    r1 = ((int64_t)y0 + size - n->qy0) * n->side / n->qsize;
    if (c1 < 0 || r1 < 0 || c0 >= n->side || r0 >= n->side) return 0;
    if (c0 < 0) c0 = 0;
    if (r0 < 0) r0 = 0;
    if (c1 >= n->side) c1 = n->side - 1;
    if (r1 >= n->side) r1 = n->side - 1;
    for (uint32_t y = (uint32_t)r0 / TN_MOVING_TILE; y <= (uint32_t)r1 / TN_MOVING_TILE; ++y)
        for (uint32_t x = (uint32_t)c0 / TN_MOVING_TILE; x <= (uint32_t)c1 / TN_MOVING_TILE; ++x)
            if (n->moving_texels[y * TN_MOVING_SIDE + x]) return 1;
    return 0;
}

void terrain_native_light(terrain_native_t* n, int x0, int y0, int size, const uint8_t* pixels, unsigned w, unsigned h,
                          unsigned pitch, const uint32_t* rect, int frozen) {
    int32_t c0, c1, r0, r1;
    int changed = 0;
    if (!n || !pixels || size <= 0 || !w || !h || pitch < w) return;
    if (rect && (rect[0] >= w || rect[1] >= h || !rect[2] || !rect[3] ||
                 rect[2] > w - rect[0] || rect[3] > h - rect[1])) return;
    n->frozen = n->frozen || frozen;
    c0 = (int32_t)(((int64_t)x0 - n->qx0) * n->side / n->qsize);
    r0 = (int32_t)(((int64_t)y0 - n->qy0) * n->side / n->qsize);
    c1 = (int32_t)(((int64_t)x0 + size - n->qx0) * n->side / n->qsize + 1);
    r1 = (int32_t)(((int64_t)y0 + size - n->qy0) * n->side / n->qsize + 1);
    if (c0 < 0) c0 = 0;
    if (r0 < 0) r0 = 0;
    if (c1 > (int32_t)n->side) c1 = (int32_t)n->side;
    if (r1 > (int32_t)n->side) r1 = (int32_t)n->side;
    for (int32_t cy = r0; cy < r1; ++cy) {
        const double qy = (double)n->qy0 + ((double)cy + 0.5) * (double)n->qsize / (double)n->side;
        if (qy < y0 || qy >= (double)y0 + size) continue;
        const unsigned row = (unsigned)(((double)y0 + size - qy) * h / size);
        if (row >= h || (rect && (row < rect[1] || row - rect[1] >= rect[3]))) continue;
        for (int32_t cx = c0; cx < c1; ++cx) {
            const double qx = (double)n->qx0 + ((double)cx + 0.5) * (double)n->qsize / (double)n->side;
            if (qx < x0 || qx >= (double)x0 + size) continue;
            const unsigned col = (unsigned)((qx - x0) * w / size);
            if (col >= w || (rect && (col < rect[0] || col - rect[0] >= rect[2]))) continue;
            const uint32_t at = grid_index(n, (uint32_t)cx, (uint32_t)cy);
            const uint8_t* src;
            unsigned light, base;
            src = pixels + ((size_t)row * pitch + (size_t)col) * 2u;
            light = src[1] & 31u;
            if (!rect) {
                n->baseline[at] = (uint8_t)light;
                if (!n->frozen && !n->generated) {
                    const uint8_t value = (uint8_t)(light * 255u / 31u);
                    if (n->light[2u * at] != value) {
                        n->light[2u * at] = value;
                        changed = 1;
                    }
                    n->seen[at] = 1;
                    n->lit = 1;
                }
                base = light;
            } else if (n->baseline[at] != TN_LIGHT_UNSET) {
                /* A dirty rectangle restores the page's own static light before adding moving shadows. */
                base = n->baseline[at];
            } else {
                base = ((unsigned)n->light[2u * at] * 31u + 127u) / 255u;
            }
            const uint8_t delta = base > light ? (uint8_t)((base - light) * 255u / 31u) : 0;
            if (n->light[2u * at + 1u] != delta) {
                if (!delta) {
                    --*moving_tile(n, (uint32_t)cx, (uint32_t)cy);
                    --n->moving;
                } else if (!n->light[2u * at + 1u]) {
                    ++*moving_tile(n, (uint32_t)cx, (uint32_t)cy);
                    ++n->moving;
                }
                n->light[2u * at + 1u] = delta;
                changed = 1;
            }
        }
    }
    if (changed) {
        mark_dirty(n, (uint32_t)c0, (uint32_t)r0, (uint32_t)c1, (uint32_t)r1);
        n->revision++;
        n->view.revision = n->revision;
        n->light_updates++;
    }
}

void terrain_native_default_light(terrain_native_t* n, unsigned light) {
    size_t i;
    if (!n) return;
    if (light > 31u) light = 31u;
    for (i = 0; i < (size_t)n->side * n->side; ++i)
        if (!n->seen[i]) n->light[2u * i] = (uint8_t)(light * 255u / 31u);
    n->revision++;
    n->view.revision = n->revision;
    mark_dirty(n, 0, 0, n->side, n->side);
}

typedef struct {
    float* value;
    uint8_t* weight;
    uint32_t side;
} light_level_t;

static void light_levels_free(light_level_t* level, unsigned count) {
    for (unsigned i = 0; i <= count; ++i) {
        free(level[i].value);
        free(level[i].weight);
    }
}

/* Pull the lit texels down to coarse averages, then fill every gap from the level above: no axis copies, no blocks. */
static int light_fill_smooth(terrain_native_t* n) {
    unsigned levels = 0, side;
    light_level_t* level;
    for (side = n->side; side > 1; side >>= 1) ++levels;
    level = (light_level_t*)calloc(levels + 1u, sizeof *level);
    if (!level) return 0;
    for (unsigned l = 0; l <= levels; ++l) {
        level[l].side = n->side >> l;
        if (!level[l].side) level[l].side = 1;
        level[l].value = (float*)calloc((size_t)level[l].side * level[l].side, sizeof *level[l].value);
        level[l].weight = (uint8_t*)calloc((size_t)level[l].side * level[l].side, 1);
        if (!level[l].value || !level[l].weight) {
            light_levels_free(level, levels);
            free(level);
            return 0;
        }
    }
    for (uint32_t at = 0; at < n->side * n->side; ++at)
        if (n->seen[at]) {
            level[0].value[at] = n->light[2u * at];
            level[0].weight[at] = 1;
        }
    for (unsigned l = 1; l <= levels; ++l) {
        const light_level_t* src = &level[l - 1];
        light_level_t* dst = &level[l];
        for (uint32_t y = 0; y < dst->side; ++y)
            for (uint32_t x = 0; x < dst->side; ++x) {
                double sum = 0;
                unsigned used = 0;
                for (unsigned dy = 0; dy < 2; ++dy)
                    for (unsigned dx = 0; dx < 2; ++dx) {
                        const uint32_t sx = 2u * x + dx, sy = 2u * y + dy;
                        if (sx >= src->side || sy >= src->side) continue;
                        const uint32_t at = sy * src->side + sx;
                        if (!src->weight[at]) continue;
                        sum += src->value[at];
                        ++used;
                    }
                if (used) {
                    const uint32_t at = y * dst->side + x;
                    dst->value[at] = (float)(sum / used);
                    dst->weight[at] = 1;
                }
            }
    }
    for (unsigned l = levels; l-- > 0;) {
        light_level_t* fine = &level[l];
        const light_level_t* coarse = &level[l + 1];
        for (uint32_t y = 0; y < fine->side; ++y)
            for (uint32_t x = 0; x < fine->side; ++x) {
                const uint32_t at = y * fine->side + x;
                double fx, fy, sum = 0, weights = 0;
                int x0, y0, x1, y1;
                if (fine->weight[at]) continue;
                fx = 0.5 * (double)x - 0.25;
                fy = 0.5 * (double)y - 0.25;
                x0 = (int)floor(fx);
                y0 = (int)floor(fy);
                fx -= x0;
                fy -= y0;
                x1 = x0 + 1;
                y1 = y0 + 1;
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 >= (int)coarse->side) x1 = (int)coarse->side - 1;
                if (y1 >= (int)coarse->side) y1 = (int)coarse->side - 1;
                if (x0 >= (int)coarse->side) x0 = (int)coarse->side - 1;
                if (y0 >= (int)coarse->side) y0 = (int)coarse->side - 1;
                for (unsigned k = 0; k < 4; ++k) {
                    const int sx = (k & 1) ? x1 : x0, sy = (k & 2) ? y1 : y0;
                    const double w = ((k & 1) ? fx : 1.0 - fx) * ((k & 2) ? fy : 1.0 - fy);
                    const uint32_t sat = (uint32_t)sy * coarse->side + (uint32_t)sx;
                    if (!coarse->weight[sat] || w <= 0) continue;
                    sum += coarse->value[sat] * w;
                    weights += w;
                }
                if (weights > 0.0) {
                    fine->value[at] = (float)(sum / weights);
                    fine->weight[at] = 1;
                }
            }
    }
    for (uint32_t at = 0; at < n->side * n->side; ++at) {
        float v = level[0].value[at];
        if (v < 0.0f) v = 0.0f;
        if (v > 255.0f) v = 255.0f;
        n->light[2u * at] = (uint8_t)(v + 0.5f);
    }
    light_levels_free(level, levels);
    free(level);
    return 1;
}

/* The first rasters the game renders cover a small part of the square; the rest keeps the nearest lit texel. */
static void light_fill_nearest(terrain_native_t* n) {
    uint32_t x, y;
    for (y = 0; y < n->side; ++y)
        for (x = 0; x < n->side; ++x) {
            const uint32_t at = grid_index(n, x, y);
            if (n->seen[at]) continue;
            if (x && n->seen[at - 1]) {
                n->light[2u * at] = n->light[2u * (at - 1u)];
            } else if (y && n->seen[at - n->side]) {
                n->light[2u * at] = n->light[2u * (at - n->side)];
            } else {
                continue;
            }
            n->seen[at] = 2;
        }
    for (y = n->side; y-- > 0;)
        for (x = n->side; x-- > 0;) {
            const uint32_t at = grid_index(n, x, y);
            if (n->seen[at]) continue;
            if (x + 1u < n->side && n->seen[at + 1u]) {
                n->light[2u * at] = n->light[2u * (at + 1u)];
            } else if (y + 1u < n->side && n->seen[at + n->side]) {
                n->light[2u * at] = n->light[2u * (at + n->side)];
            } else {
                continue;
            }
            n->seen[at] = 2;
        }
    for (y = 0; y < n->side; ++y)
        for (x = 0; x < n->side; ++x)
            if (!n->seen[grid_index(n, x, y)]) n->light[2u * grid_index(n, x, y)] = n->light[0];
}

void terrain_native_freeze(terrain_native_t* n) {
    uint32_t missing = 0;
    if (!n || !n->lit || n->frozen) return;
    if (n->generated) {
        n->frozen = 1;
        return;
    }
    for (uint32_t at = 0; at < n->side * n->side; ++at)
        if (!n->seen[at]) ++missing;
    if (missing && !light_fill_smooth(n)) light_fill_nearest(n);
    n->frozen = 1;
    n->revision++;
    n->view.revision = n->revision;
    mark_dirty(n, 0, 0, n->side, n->side);
    if (missing)
        host_log("terrain", "terrain light: %u of %u texels interpolated from initial rasters", missing, n->side * n->side);
}

void terrain_native_stats(const terrain_native_t* n, terrain_native_stats_t* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!n) return;
    out->side = n->side;
    out->triangles = n->source.triangle_count;
    out->materials = n->material_slices;
    out->base_texels = n->base_texels;
    out->light_texels = n->side * n->side;
    out->texels_per_metre = n->texels_per_metre;
    out->light_updates = n->light_updates;
}
