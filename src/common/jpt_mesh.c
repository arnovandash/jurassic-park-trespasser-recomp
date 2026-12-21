#include "jpt_mesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NO_SURFACE UINT32_MAX
#define MAX_STRIDE 64u
#define TILE_SLACK 0.0025f

typedef struct { uint32_t count, data; } array_t;

const jpt_mesh_layout_t* jpt_mesh_layout(unsigned lift) {
    /* CRenderShape reads bCacheableMesh at +0x7C and bUnlit at +0x7E in all three lifts. */
    static const jpt_mesh_layout_t layout = {
        0x18, 0x20, 0x28, 0x30, 0x38, 0x54, 0x7C, 0x7D, 0x7E,
        0x28, 0x00, 0x08, 0x18, 0x1C, 0x20, 0x24,
        0x20, 0x00, 0x04, 0x10, 0x18, 0x1C,
        0x04, 0x28,
    };
    return lift < 3u ? &layout : NULL;
}

const char* jpt_mesh_verdict_name(jpt_mesh_verdict_t verdict) {
    static const char* const names[JPT_MESH_VERDICTS] = {
        "accepted", "unreadable or too large", "bump mapped", "image cache polygon",
        "draw clip", "alpha colour", "no texture", "water or terrain", "polygon without a finite plane",
    };
    return (unsigned)verdict < JPT_MESH_VERDICTS ? names[verdict] : "?";
}

const char* jpt_mesh_failure_name(jpt_mesh_failure_t failure) {
    static const char* const names[JPT_MESH_FAILURES] = {
        "decoded", "unreadable header", "counts out of range", "out of memory", "unreadable or non-finite points",
        "unreadable vertex", "vertex point outside the points", "vertex point index differs from its pointer",
        "non-finite vertex normal or UV", "unreadable surface or texture", "unreadable polygon",
        "polygon corners outside the vertex pointers", "polygon surface outside the surfaces",
        "corner outside the vertices",
    };
    return (unsigned)failure < JPT_MESH_FAILURES ? names[failure] : "?";
}

static int all_finite(const float* v, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (!isfinite(v[i]) || fabsf(v[i]) > 1.0e8f) return 0;
    return 1;
}

static int read_array(jpt_geometry_read_fn read, void* ctx, uint32_t base, uint32_t offset, array_t* out) {
    return jpt_geometry_read(read, ctx, base, offset, out, sizeof *out);
}

/* The index of `item` in an array of `count` items of `stride` bytes at `data`, or UINT32_MAX. */
static uint32_t index_of(uint32_t item, uint32_t data, uint32_t count, uint32_t stride) {
    const uint32_t offset = item - data;
    if (item < data || offset % stride || offset / stride >= count) return UINT32_MAX;
    return offset / stride;
}

void jpt_mesh_free(jpt_mesh_t* mesh) {
    free(mesh->points);
    free(mesh->vertices);
    free(mesh->polygons);
    free(mesh->corners);
    free(mesh->surfaces);
    memset(mesh, 0, sizeof *mesh);
}

static jpt_mesh_failure_t decode_vertices(jpt_mesh_t* out, const jpt_mesh_layout_t* L, jpt_geometry_read_fn read, void* ctx, array_t vertices,
                           array_t points) {
    uint8_t raw[MAX_STRIDE];
    for (uint32_t i = 0; i < vertices.count; ++i) {
        jpt_mesh_vertex_t* v = &out->vertices[i];
        uint32_t point, point_index;
        if (!jpt_geometry_read(read, ctx, vertices.data, i * L->vertex_stride, raw, L->vertex_stride)) return JPT_MESH_FAIL_VERTEX_READ;
        memcpy(&point, raw + L->vertex_point, 4);
        memcpy(&point_index, raw + L->vertex_point_index, 4);
        memcpy(v->normal, raw + L->vertex_normal, sizeof v->normal);
        memcpy(v->uv, raw + L->vertex_uv, sizeof v->uv);
        v->point = index_of(point, points.data, points.count, 12u);
        if (v->point == UINT32_MAX) return JPT_MESH_FAIL_VERTEX_POINT;
        if (v->point != point_index) return JPT_MESH_FAIL_VERTEX_POINT_INDEX;
        if (!all_finite(v->normal, 3) || !all_finite(v->uv, 2)) return JPT_MESH_FAIL_VERTEX_VALUES;
    }
    return JPT_MESH_DECODED;
}

static jpt_mesh_failure_t decode_surfaces(jpt_mesh_t* out, const jpt_mesh_layout_t* L, jpt_geometry_read_fn read, void* ctx, array_t surfaces) {
    for (uint32_t i = 0; i < surfaces.count; ++i) {
        jpt_mesh_surface_t* s = &out->surfaces[i];
        if (!jpt_geometry_read(read, ctx, surfaces.data, i * L->surface_stride, &s->texture, 4)) return JPT_MESH_FAIL_SURFACE;
        s->features = 0;
        if (s->texture && !jpt_geometry_read(read, ctx, s->texture, L->texture_features, &s->features, 4)) return JPT_MESH_FAIL_SURFACE;
    }
    return JPT_MESH_DECODED;
}

/* CAGPTextureMemManager::SetTilingFlags' test, per polygon and axis. */
static uint8_t one_tile(const jpt_mesh_t* mesh, const jpt_mesh_polygon_t* p) {
    uint8_t axes = JPT_MESH_ONE_TILE_U | JPT_MESH_ONE_TILE_V;
    for (uint32_t c = p->first; c < p->first + p->count; ++c) {
        const float* uv = mesh->vertices[mesh->corners[c]].uv;
        if (!(uv[0] >= -TILE_SLACK && uv[0] <= 1.0f + TILE_SLACK)) axes &= (uint8_t)~JPT_MESH_ONE_TILE_U;
        if (!(uv[1] >= -TILE_SLACK && uv[1] <= 1.0f + TILE_SLACK)) axes &= (uint8_t)~JPT_MESH_ONE_TILE_V;
    }
    return axes;
}

uint8_t jpt_mesh_address(const jpt_mesh_polygon_t* polygon, uint8_t address, int transparent) {
    int u = address == 1u || address == 2u, v = address == 1u || address == 3u;
    if (!transparent || address > 3u) return address;
    if (polygon->one_tile & JPT_MESH_ONE_TILE_U) u = 0;
    if (polygon->one_tile & JPT_MESH_ONE_TILE_V) v = 0;
    return u && v ? 1u : u ? 2u : v ? 3u : 0u;
}

static jpt_mesh_failure_t decode_polygons(jpt_mesh_t* out, const jpt_mesh_layout_t* L, jpt_geometry_read_fn read, void* ctx, array_t polygons,
                           array_t pointers, array_t vertices, array_t surfaces) {
    uint8_t raw[MAX_STRIDE];
    uint32_t capacity = pointers.count;
    out->corners = (uint16_t*)malloc((size_t)capacity * sizeof *out->corners);
    if (!out->corners) return JPT_MESH_FAIL_MEMORY;
    for (uint32_t i = 0; i < polygons.count; ++i) {
        jpt_mesh_polygon_t* p = &out->polygons[i];
        array_t ring;
        uint32_t surface, bump, first;
        if (!jpt_geometry_read(read, ctx, polygons.data, i * L->polygon_stride, raw, L->polygon_stride)) return JPT_MESH_FAIL_POLYGON_READ;
        memcpy(&ring, raw + L->polygon_corners, sizeof ring);
        memcpy(p->plane, raw + L->polygon_plane, sizeof p->plane);
        memcpy(&surface, raw + L->polygon_surface, 4);
        memcpy(&bump, raw + L->polygon_bump, 4);
        memcpy(&p->area, raw + L->polygon_area, 4);
        p->bits = raw[L->polygon_bits] & 0x0Fu;
        p->bump = bump != 0;
        first = index_of(ring.data, pointers.data, pointers.count, 4u);
        if (ring.count < 3u || ring.count > JPT_MESH_MAX_CORNERS || first == UINT32_MAX || ring.count > pointers.count - first)
            return JPT_MESH_FAIL_POLYGON_RING;
        if (!all_finite(p->plane, 4)) {
            p->bits |= JPT_MESH_DEGENERATE;
            memset(p->plane, 0, sizeof p->plane);
        }
        if (!all_finite(&p->area, 1)) {
            p->bits |= JPT_MESH_NO_AREA;
            p->area = 0.0f;
        }
        p->surface = surface ? index_of(surface, surfaces.data, surfaces.count, L->surface_stride) : NO_SURFACE;
        if (surface && p->surface == NO_SURFACE) return JPT_MESH_FAIL_POLYGON_SURFACE;
        if (out->corner_count + ring.count > capacity) {
            uint16_t* grown;
            capacity = capacity * 2u + JPT_MESH_MAX_CORNERS;
            grown = (uint16_t*)realloc(out->corners, (size_t)capacity * sizeof *grown);
            if (!grown) return JPT_MESH_FAIL_MEMORY;
            out->corners = grown;
        }
        p->first = out->corner_count;
        p->count = ring.count;
        for (uint32_t c = 0; c < ring.count; ++c) {
            uint32_t vertex, index;
            if (!jpt_geometry_read(read, ctx, ring.data, c * 4u, &vertex, 4)) return JPT_MESH_FAIL_POLYGON_RING;
            index = index_of(vertex, vertices.data, vertices.count, L->vertex_stride);
            if (index == UINT32_MAX) return JPT_MESH_FAIL_CORNER;
            out->corners[out->corner_count++] = (uint16_t)index;
        }
        p->one_tile = one_tile(out, p);
    }
    return JPT_MESH_DECODED;
}

static jpt_mesh_failure_t decode(jpt_mesh_t* out, const jpt_mesh_layout_t* L, jpt_geometry_read_fn read, void* ctx, uint32_t mesh) {
    array_t polygons, pointers, vertices, points, surfaces;
    uint8_t flags[3];
    jpt_mesh_failure_t why;
    if (!L || L->vertex_stride > MAX_STRIDE || L->polygon_stride > MAX_STRIDE ||
        !read_array(read, ctx, mesh, L->polygons, &polygons) || !read_array(read, ctx, mesh, L->vertex_pointers, &pointers) ||
        !read_array(read, ctx, mesh, L->vertices, &vertices) || !read_array(read, ctx, mesh, L->points, &points) ||
        !read_array(read, ctx, mesh, L->surfaces, &surfaces) ||
        !jpt_geometry_read(read, ctx, mesh, L->volume_max, out->volume_max, sizeof out->volume_max) ||
        !jpt_geometry_read(read, ctx, mesh, L->cacheable, flags, sizeof flags))
        return JPT_MESH_FAIL_HEADER;
    if (!polygons.count || polygons.count > JPT_MESH_MAX_ITEMS || !vertices.count || vertices.count > JPT_MESH_MAX_ITEMS ||
        !points.count || points.count > JPT_MESH_MAX_ITEMS || surfaces.count > JPT_MESH_MAX_ITEMS ||
        pointers.count < 3u || pointers.count > JPT_MESH_MAX_ITEMS * 4u)
        return JPT_MESH_FAIL_COUNTS;
    out->cacheable = flags[0] != 0;
    out->always_face = flags[L->always_face - L->cacheable] != 0;
    out->unlit = flags[L->unlit - L->cacheable] != 0;
    out->points = (float (*)[3])malloc((size_t)points.count * sizeof *out->points);
    out->vertices = (jpt_mesh_vertex_t*)malloc((size_t)vertices.count * sizeof *out->vertices);
    out->polygons = (jpt_mesh_polygon_t*)malloc((size_t)polygons.count * sizeof *out->polygons);
    out->surfaces = (jpt_mesh_surface_t*)malloc((size_t)(surfaces.count ? surfaces.count : 1u) * sizeof *out->surfaces);
    if (!out->points || !out->vertices || !out->polygons || !out->surfaces) return JPT_MESH_FAIL_MEMORY;
    if (!jpt_geometry_read(read, ctx, points.data, 0, out->points, points.count * 12u) ||
        !all_finite(&out->points[0][0], points.count * 3u) || !all_finite(out->volume_max, 3))
        return JPT_MESH_FAIL_POINTS;
    if ((why = decode_vertices(out, L, read, ctx, vertices, points)) != JPT_MESH_DECODED ||
        (why = decode_surfaces(out, L, read, ctx, surfaces)) != JPT_MESH_DECODED ||
        (why = decode_polygons(out, L, read, ctx, polygons, pointers, vertices, surfaces)) != JPT_MESH_DECODED)
        return why;
    out->point_count = points.count;
    out->vertex_count = vertices.count;
    out->polygon_count = polygons.count;
    out->surface_count = surfaces.count;
    return JPT_MESH_DECODED;
}

int jpt_mesh_decode(jpt_mesh_t* out, const jpt_mesh_layout_t* L, jpt_geometry_read_fn read, void* ctx, uint32_t mesh,
                    jpt_mesh_failure_t* why) {
    jpt_mesh_failure_t failure;
    memset(out, 0, sizeof *out);
    out->mesh = mesh;
    failure = decode(out, L, read, ctx, mesh);
    if (why) *why = failure;
    if (failure == JPT_MESH_DECODED) {
        static uint32_t decodes;
        if (!++decodes) ++decodes;
        out->id = decodes;
        return 1;
    }
    jpt_mesh_free(out);
    return 0;
}

void jpt_mesh_review(const jpt_mesh_t* mesh, jpt_mesh_review_t* out) {
    memset(out, 0, sizeof *out);
    for (uint32_t i = 0; i < mesh->polygon_count; ++i) {
        const jpt_mesh_polygon_t* p = &mesh->polygons[i];
        const jpt_mesh_surface_t* s = p->surface != NO_SURFACE ? &mesh->surfaces[p->surface] : NULL;
        jpt_mesh_verdict_t why = JPT_MESH_ACCEPTED;
        if (p->bits & JPT_MESH_NO_AREA) out->no_area++;
        if ((p->bits & JPT_MESH_DEGENERATE) && !(p->bits & (JPT_MESH_OCCLUDE | JPT_MESH_HIDDEN))) {
            out->rejected[JPT_MESH_REJECT_NO_PLANE]++;
            if (out->verdict == JPT_MESH_ACCEPTED) out->verdict = JPT_MESH_REJECT_NO_PLANE;
            continue;
        }
        if (p->bits & JPT_MESH_NOT_DRAWN) {
            out->skipped++;
            continue;
        }
        if (p->bits & JPT_MESH_CACHE) why = JPT_MESH_REJECT_IMAGE_CACHE;
        else if (!s || !s->texture) why = JPT_MESH_REJECT_NO_TEXTURE;
        else if (p->bump || (s->features & JPT_ERF_BUMP)) why = JPT_MESH_REJECT_BUMP;
        else if (s->features & JPT_ERF_DRAW_CLIP) why = JPT_MESH_REJECT_DRAW_CLIP;
        else if (s->features & JPT_ERF_ALPHA_COLOUR) why = JPT_MESH_REJECT_ALPHA;
        else if (s->features & (JPT_ERF_SOURCE_WATER | JPT_ERF_SOURCE_TERRAIN)) why = JPT_MESH_REJECT_WATER;
        if (why != JPT_MESH_ACCEPTED) {
            out->rejected[why]++;
            if (out->verdict == JPT_MESH_ACCEPTED) out->verdict = why;
            continue;
        }
        out->drawn++;
        if (p->bits & JPT_MESH_CURVED) out->curved++;
        if (s->features & JPT_ERF_TRANSPARENT) out->transparent++;
    }
}

static uint32_t slot_of(const jpt_mesh_cache_t* cache, uint32_t mesh) {
    return (uint32_t)((mesh >> 2) * 2654435761u) & (cache->capacity - 1u);
}

void jpt_mesh_cache_clear(jpt_mesh_cache_t* cache) {
    for (uint32_t i = 0; i < cache->capacity; ++i)
        if (cache->slots[i].decoded) {
            jpt_mesh_free(cache->slots[i].decoded);
            free(cache->slots[i].decoded);
        }
    free(cache->slots);
    cache->slots = NULL;
    cache->capacity = cache->used = cache->world = 0;
}

static int grow(jpt_mesh_cache_t* cache) {
    const uint32_t old_capacity = cache->capacity, capacity = old_capacity ? old_capacity * 2u : 1024u;
    jpt_mesh_entry_t *old = cache->slots, *slots = (jpt_mesh_entry_t*)calloc(capacity, sizeof *slots);
    if (!slots) return 0;
    cache->slots = slots;
    cache->capacity = capacity;
    for (uint32_t i = 0; i < old_capacity; ++i) {
        uint32_t at;
        if (!old[i].mesh) continue;
        for (at = slot_of(cache, old[i].mesh); slots[at].mesh; at = (at + 1u) & (capacity - 1u)) {}
        slots[at] = old[i];
    }
    free(old);
    return 1;
}

static void fill(jpt_mesh_cache_t* cache, jpt_mesh_entry_t* e, const jpt_mesh_layout_t* L, jpt_geometry_read_fn read, void* ctx) {
    jpt_mesh_t* decoded = (jpt_mesh_t*)malloc(sizeof *decoded);
    memset(&e->review, 0, sizeof e->review);
    cache->decodes++;
    e->failure = JPT_MESH_FAIL_MEMORY;
    if (decoded && jpt_mesh_decode(decoded, L, read, ctx, e->mesh, &e->failure)) {
        e->decoded = decoded;
        jpt_mesh_review(decoded, &e->review);
        return;
    }
    free(decoded);
    e->decoded = NULL;
    e->review.verdict = JPT_MESH_REJECT_DECODE;
    cache->failures++;
    cache->failed[e->failure]++;
}

const jpt_mesh_entry_t* jpt_mesh_cache_get(jpt_mesh_cache_t* cache, uint32_t world, const jpt_mesh_layout_t* L,
                                           jpt_geometry_read_fn read, void* ctx, uint32_t mesh) {
    array_t polygons, points;
    jpt_mesh_entry_t* e;
    uint32_t at;
    if (!mesh || !L || !read_array(read, ctx, mesh, L->polygons, &polygons) || !read_array(read, ctx, mesh, L->points, &points))
        return NULL;
    if (world != cache->world) {
        jpt_mesh_cache_clear(cache);
        cache->world = world;
    }
    if ((cache->used + 1u) * 2u > cache->capacity && !grow(cache)) return NULL;
    for (at = slot_of(cache, mesh); cache->slots[at].mesh && cache->slots[at].mesh != mesh; at = (at + 1u) & (cache->capacity - 1u)) {}
    e = &cache->slots[at];
    if (e->mesh) {
        if (e->polygon_count == polygons.count && e->polygons_data == polygons.data && e->points_data == points.data) return e;
        /* The address now holds another mesh. */
        cache->refreshes++;
        if (e->decoded) {
            jpt_mesh_free(e->decoded);
            free(e->decoded);
        }
    } else {
        cache->used++;
        e->mesh = mesh;
    }
    e->polygon_count = polygons.count;
    e->polygons_data = polygons.data;
    e->points_data = points.data;
    fill(cache, e, L, read, ctx);
    return e;
}

const jpt_render_layout_t* jpt_render_layout(unsigned lift) {
    static const jpt_render_layout_t layout = { 0x7C, 0x00, 0x08, 0x0C, 0x10, 0x78, 0x00, 0x18, 0x1C };
    return lift < 3u ? &layout : NULL;
}

static int near_point(const float a[3], const float b[3]) {
    for (unsigned i = 0; i < 3; ++i)
        if (fabsf(a[i] - b[i]) > 1.0e-3f * (fabsf(a[i]) + fabsf(b[i]) + 1.0f)) return 0;
    return 1;
}

static void to_camera(const float m[12], const float p[3], float out[3]) {
    for (unsigned i = 0; i < 3; ++i) out[i] = p[0] * m[i] + p[1] * m[3 + i] + p[2] * m[6 + i] + m[9 + i];
}

typedef struct {
    uint32_t vertex[JPT_MESH_MAX_CORNERS];
    float uv[JPT_MESH_MAX_CORNERS][2], camera[JPT_MESH_MAX_CORNERS][3], intensity[JPT_MESH_MAX_CORNERS];
    uint32_t count, features, texture, address;
    float face;
} render_polygon_t;

static int read_render_polygon(render_polygon_t* r, const jpt_render_layout_t* L, jpt_geometry_read_fn read, void* ctx, uint32_t at) {
    struct { uint32_t count, data; } ring;
    if (!jpt_geometry_read(read, ctx, at, L->polygon_vertices, &ring, sizeof ring) || ring.count < 3u ||
        ring.count > JPT_MESH_MAX_CORNERS || !jpt_geometry_read(read, ctx, at, L->polygon_features, &r->features, 4) ||
        !jpt_geometry_read(read, ctx, at, L->polygon_texture, &r->texture, 4) ||
        !jpt_geometry_read(read, ctx, at, L->polygon_face_light, &r->face, 4) ||
        !jpt_geometry_read(read, ctx, at, L->polygon_address, &r->address, 4) ||
        !jpt_geometry_read(read, ctx, ring.data, 0, r->vertex, ring.count * 4u))
        return 0;
    r->count = ring.count;
    for (uint32_t k = 0; k < ring.count; ++k)
        if (!jpt_geometry_read(read, ctx, r->vertex[k], L->vertex_camera, r->camera[k], sizeof r->camera[k]) ||
            !jpt_geometry_read(read, ctx, r->vertex[k], L->vertex_intensity, &r->intensity[k], 4) ||
            !jpt_geometry_read(read, ctx, r->vertex[k], L->vertex_uv, r->uv[k], sizeof r->uv[k]))
            return 0;
    return 1;
}

static int same_polygon(const jpt_mesh_t* mesh, uint32_t j, const render_polygon_t* r, const float m[12]) {
    const jpt_mesh_polygon_t* p = &mesh->polygons[j];
    if (p->count != r->count || (p->bits & JPT_MESH_NOT_DRAWN) || p->surface >= mesh->surface_count ||
        mesh->surfaces[p->surface].texture != r->texture)
        return 0;
    for (uint32_t k = 0; k < r->count; ++k) {
        const jpt_mesh_vertex_t* v = &mesh->vertices[mesh->corners[p->first + k]];
        float camera[3];
        if (v->uv[0] != r->uv[k][0] || v->uv[1] != r->uv[k][1]) return 0;
        to_camera(m, mesh->points[v->point], camera);
        if (!near_point(camera, r->camera[k])) return 0;
    }
    return 1;
}

/* Which corner of polygon j each render vertex is, by its UV and camera point; UINT32_MAX for a vertex the clipper made. */
static uint32_t kept_corners(const jpt_mesh_t* mesh, uint32_t j, const render_polygon_t* r, const float m[12], uint32_t corner[]) {
    const jpt_mesh_polygon_t* p = &mesh->polygons[j];
    uint32_t kept = 0;
    if ((p->bits & JPT_MESH_NOT_DRAWN) || p->surface >= mesh->surface_count || mesh->surfaces[p->surface].texture != r->texture)
        return 0;
    for (uint32_t k = 0; k < r->count; ++k) {
        corner[k] = UINT32_MAX;
        for (uint32_t c = 0; c < p->count; ++c) {
            const jpt_mesh_vertex_t* v = &mesh->vertices[mesh->corners[p->first + c]];
            float camera[3];
            if (v->uv[0] != r->uv[k][0] || v->uv[1] != r->uv[k][1]) continue;
            to_camera(m, mesh->points[v->point], camera);
            if (!near_point(camera, r->camera[k])) continue;
            corner[k] = c;
            kept++;
            break;
        }
    }
    return kept;
}

static void store_light(jpt_mesh_lighting_t* l, const jpt_mesh_polygon_t* p, uint32_t corner, float value) {
    const uint32_t at = p->first + corner;
    if (l->light[at] != value || !l->seen[at]) {
        l->light[at] = value;
        l->colour_ok[at] = 0;
    }
    l->seen[at] = 1;
}

/* How far past the last matched polygon a clipped one is looked for. */
#define PARTIAL_WINDOW 64u

jpt_mesh_capture_t jpt_mesh_capture_lighting(jpt_mesh_lighting_t* lighting, const jpt_mesh_t* mesh, const float m[12],
                                             const jpt_render_layout_t* L, jpt_geometry_read_fn read, void* ctx, uint32_t data,
                                             uint32_t first, uint32_t end) {
    jpt_mesh_capture_t out = { 0, 0 };
    render_polygon_t r;
    uint32_t cursor = 0, corner[JPT_MESH_MAX_CORNERS];
    if (!lighting || !lighting->light || lighting->mesh != mesh->mesh || !L || end < first) return out;
    for (uint32_t i = first; i < end; ++i) {
        uint32_t j, kept = 0;
        int whole;
        if (!read_render_polygon(&r, L, read, ctx, data + i * L->polygon_stride)) {
            out.unmatched++;
            continue;
        }
        for (j = cursor; j < mesh->polygon_count && !same_polygon(mesh, j, &r, m); ++j) {}
        whole = j < mesh->polygon_count;
        if (!whole) {
            /* Neighbours share an edge's two corners: a face value needs a third to name its polygon. */
            const uint32_t last = cursor + PARTIAL_WINDOW < mesh->polygon_count ? cursor + PARTIAL_WINDOW : mesh->polygon_count;
            const uint32_t needed = (r.features & JPT_RENDER_LIGHT_SHADE) ? 2u : 3u;
            for (j = cursor; j < last && (kept = kept_corners(mesh, j, &r, m, corner)) < needed; ++j) {}
            if (j == last) {
                out.unmatched++;
                continue;
            }
        }
        {
            const jpt_mesh_polygon_t* p = &mesh->polygons[j];
            const int shaded = (r.features & JPT_RENDER_LIGHT_SHADE) != 0;
            uint32_t seen = 0;
            if ((!shaded && !isfinite(r.face)) || r.address > 3u) {
                out.unmatched++;
                continue;
            }
            for (uint32_t k = 0; k < r.count; ++k) {
                const uint32_t c = whole ? k : corner[k];
                if (c == UINT32_MAX || (shaded && !(r.intensity[k] >= 0.0f))) continue;
                store_light(lighting, p, c, shaded ? r.intensity[k] : r.face);
            }
            if (!shaded)
                for (uint32_t c = 0; c < p->count; ++c) store_light(lighting, p, c, r.face);
            for (uint32_t c = 0; c < p->count; ++c) seen += lighting->seen[p->first + c];
            lighting->features[j] = r.features;
            lighting->address[j] = (uint8_t)r.address;
            if (seen == p->count && !lighting->lit[j]) {
                lighting->lit[j] = 1;
                lighting->lit_polygons++;
            }
            cursor = whole ? j + 1u : j;
            out.matched++;
        }
    }
    if (out.matched && lighting->lit_polygons < lighting->drawable_polygons) jpt_mesh_lighting_share(lighting, mesh);
    return out;
}

void jpt_mesh_lighting_share(jpt_mesh_lighting_t* l, const jpt_mesh_t* mesh) {
    float* light;
    uint8_t* known;
    uint32_t* model;
    if (!l || !l->light || l->mesh != mesh->mesh || !mesh->vertex_count || !mesh->surface_count) return;
    light = (float*)malloc(mesh->vertex_count * sizeof *light);
    known = (uint8_t*)calloc(mesh->vertex_count, 1);
    model = (uint32_t*)malloc(mesh->surface_count * sizeof *model);
    if (!light || !known || !model) {
        free(light);
        free(known);
        free(model);
        return;
    }
    for (uint32_t s = 0; s < mesh->surface_count; ++s) model[s] = UINT32_MAX;
    for (uint32_t j = 0; j < mesh->polygon_count; ++j) {
        const jpt_mesh_polygon_t* p = &mesh->polygons[j];
        if (!l->lit[j] || !(l->features[j] & JPT_RENDER_LIGHT_SHADE) || p->surface >= mesh->surface_count) continue;
        if (model[p->surface] == UINT32_MAX) model[p->surface] = j;
        for (uint32_t c = p->first; c < p->first + p->count; ++c) {
            light[mesh->corners[c]] = l->light[c];
            known[mesh->corners[c]] = 1;
        }
    }
    for (uint32_t j = 0; j < mesh->polygon_count; ++j) {
        const jpt_mesh_polygon_t* p = &mesh->polygons[j];
        uint32_t c, from;
        if (l->lit[j] || (p->bits & JPT_MESH_NOT_DRAWN) || p->surface >= mesh->surface_count ||
            (from = model[p->surface]) == UINT32_MAX)
            continue;
        for (c = p->first; c < p->first + p->count && (l->seen[c] || known[mesh->corners[c]]); ++c) {}
        if (c < p->first + p->count) continue;
        for (c = 0; c < p->count; ++c)
            if (!l->seen[p->first + c]) store_light(l, p, c, light[mesh->corners[p->first + c]]);
        l->features[j] = l->features[from];
        l->address[j] = l->address[from];
        l->lit[j] = 1;
        l->lit_polygons++;
    }
    free(light);
    free(known);
    free(model);
}

/* CRenderShape's face features and address mode of a polygon from its texture alone (PipeLine.cpp): the texture's
 * features the settings allow, tiled as the texture says, shaded per vertex only when curved or under positional lights. */
static int derived_face(const jpt_mesh_t* mesh, const jpt_mesh_polygon_t* p, const jpt_mesh_light_scene_t* scene,
                        uint32_t* features, uint8_t* address) {
    uint32_t erf;
    if (!scene || mesh->unlit || p->surface >= mesh->surface_count || !mesh->surfaces[p->surface].texture) return 0;
    erf = mesh->surfaces[p->surface].features;
    *features = erf & scene->state;
    if (!(p->bits & JPT_MESH_CURVED) && !scene->positional) *features &= ~JPT_RENDER_LIGHT_SHADE;
    *address = (erf & JPT_ERF_TILE_UV) ? 1u : (erf & JPT_ERF_TILE_V) ? 3u : (erf & JPT_ERF_TILE_U) ? 2u : 0u;
    return 1;
}

uint32_t jpt_mesh_lighting_compute(jpt_mesh_lighting_t* l, const jpt_mesh_t* mesh, jpt_mesh_light_fn light, void* ctx,
                                   const jpt_mesh_light_scene_t* scene, uint32_t budget, uint32_t* asked) {
    uint32_t* model;
    uint32_t spent = 0, lit = 0;
    if (!l || !l->light || l->mesh != mesh->mesh || !light || !mesh->surface_count) return 0;
    if (!(model = (uint32_t*)malloc(mesh->surface_count * sizeof *model))) return 0;
    for (uint32_t s = 0; s < mesh->surface_count; ++s) model[s] = UINT32_MAX;
    for (uint32_t j = 0; j < mesh->polygon_count; ++j) {
        const uint32_t s = mesh->polygons[j].surface;
        if (l->lit[j] && s < mesh->surface_count && model[s] == UINT32_MAX) model[s] = j;
    }
    for (uint32_t j = 0; j < mesh->polygon_count && spent < budget; ++j) {
        const jpt_mesh_polygon_t* p = &mesh->polygons[j];
        float value[JPT_MESH_MAX_CORNERS];
        uint32_t from, features, c;
        uint8_t address;
        if (l->lit[j] || (p->bits & JPT_MESH_NOT_DRAWN) || p->count < 3u || p->surface >= mesh->surface_count) continue;
        if ((from = model[p->surface]) != UINT32_MAX) {
            features = l->features[from];
            address = l->address[from];
        } else if (!derived_face(mesh, p, scene, &features, &address)) {
            continue;
        }
        if (!(features & JPT_RENDER_LIGHT)) {
            if (from == UINT32_MAX) continue;
            for (c = 0; c < p->count; ++c) value[c] = l->light[mesh->polygons[from].first];
        } else if (features & JPT_RENDER_LIGHT_SHADE) {
            for (c = 0; c < p->count; ++c) {
                value[c] = l->seen[p->first + c] ? l->light[p->first + c] : light(ctx, j, c);
                if (!(value[c] >= 0.0f) || !isfinite(value[c])) break;
            }
            spent += p->count;
            if (c < p->count) continue;
        } else {
            const float face = light(ctx, j, UINT32_MAX);
            spent++;
            if (!(face >= 0.0f) || !isfinite(face)) continue;
            for (c = 0; c < p->count; ++c) value[c] = face;
        }
        for (c = 0; c < p->count; ++c) store_light(l, p, c, value[c]);
        l->features[j] = features;
        l->address[j] = address;
        l->lit[j] = 1;
        l->lit_polygons++;
        lit++;
    }
    free(model);
    if (asked) *asked = spent;
    return lit;
}

int jpt_mesh_lighting_varies(const jpt_mesh_lighting_t* l, const jpt_mesh_t* mesh) {
    if (!l || !l->light || l->mesh != mesh->mesh) return 0;
    for (uint32_t j = 0; j < mesh->polygon_count; ++j)
        if (l->lit[j] && (l->features[j] & JPT_RENDER_LIGHT)) return 1;
    return 0;
}

int jpt_mesh_lighting_relight(jpt_mesh_lighting_t* l, const jpt_mesh_t* mesh, jpt_mesh_light_fn light, void* ctx,
                              uint32_t budget, uint32_t* asked) {
    uint32_t spent = 0;
    int ok = l && l->light && l->mesh == mesh->mesh && light;
    for (uint32_t j = 0; ok && j < mesh->polygon_count; ++j) {
        const jpt_mesh_polygon_t* p = &mesh->polygons[j];
        const int shaded = (l->features[j] & JPT_RENDER_LIGHT_SHADE) != 0;
        float value[JPT_MESH_MAX_CORNERS];
        uint32_t c;
        if (!l->lit[j] || !(l->features[j] & JPT_RENDER_LIGHT)) continue;
        if (spent + (shaded ? p->count : 1u) > budget) {
            ok = 0;
            break;
        }
        for (c = 0; c < p->count; ++c) {
            value[c] = (shaded || !c) ? light(ctx, j, shaded ? c : UINT32_MAX) : value[0];
            if (!(value[c] >= 0.0f) || !isfinite(value[c])) break;
        }
        spent += shaded ? p->count : 1u;
        if (c < p->count) {
            ok = 0;
            break;
        }
        for (c = 0; c < p->count; ++c) store_light(l, p, c, value[c]);
    }
    if (asked) *asked = spent;
    return ok;
}

/* A centimetre and about a tenth of a degree: less changes no light the game's 8-bit lighting levels can show. */
#define POSE_MOVE 0.01f
#define POSE_TURN 0.001f

int jpt_mesh_lighting_moved(const jpt_mesh_lighting_t* l, const float pose[8]) {
    if (!l || !pose || !l->posed) return 0;
    for (unsigned i = 0; i < 8u; ++i) {
        const float d = fabsf(pose[i] - l->pose[i]);
        if (!(d <= (i < 3u ? POSE_MOVE : POSE_TURN))) return 1;
    }
    return 0;
}

void jpt_mesh_lighting_set_pose(jpt_mesh_lighting_t* l, const float pose[8]) {
    if (!l || !pose || !all_finite(pose, 8)) return;
    memcpy(l->pose, pose, sizeof l->pose);
    l->posed = 1;
}

int jpt_mesh_lighting_complete(const jpt_mesh_lighting_t* lighting) {
    return lighting && lighting->light && lighting->lit_polygons >= lighting->drawable_polygons;
}

static void lighting_free(jpt_mesh_lighting_t* l) {
    free(l->light);
    free(l->features);
    free(l->lit);
    free(l->address);
    free(l->seen);
    free(l->colour);
    free(l->colour_ok);
    memset(l, 0, sizeof *l);
}

void jpt_mesh_lightings_clear(jpt_mesh_lightings_t* table) {
    for (uint32_t i = 0; i < table->capacity; ++i)
        if (table->slots[i].instance) lighting_free(&table->slots[i]);
    free(table->slots);
    table->slots = NULL;
    table->capacity = table->used = table->world = 0;
    table->moves++;
}

static uint32_t lighting_slot(uint32_t capacity, uint32_t instance, uint32_t mesh) {
    return (uint32_t)(((instance >> 2) * 2654435761u) ^ ((mesh >> 2) * 40503u)) & (capacity - 1u);
}

static int lightings_grow(jpt_mesh_lightings_t* table) {
    const uint32_t old_capacity = table->capacity, capacity = old_capacity ? old_capacity * 2u : 1024u;
    jpt_mesh_lighting_t *old = table->slots, *slots = (jpt_mesh_lighting_t*)calloc(capacity, sizeof *slots);
    if (!slots) return 0;
    for (uint32_t i = 0; i < old_capacity; ++i) {
        uint32_t at;
        if (!old[i].instance) continue;
        for (at = lighting_slot(capacity, old[i].instance, old[i].mesh); slots[at].instance; at = (at + 1u) & (capacity - 1u)) {}
        slots[at] = old[i];
    }
    free(old);
    table->slots = slots;
    table->capacity = capacity;
    table->moves++;
    return 1;
}

static int lighting_init(jpt_mesh_lighting_t* l, uint32_t instance, const jpt_mesh_t* mesh) {
    l->instance = instance;
    l->mesh = mesh->mesh;
    l->corner_count = mesh->corner_count;
    l->polygon_count = mesh->polygon_count;
    l->lit_polygons = l->drawable_polygons = 0;
    for (uint32_t j = 0; j < mesh->polygon_count; ++j)
        if (!(mesh->polygons[j].bits & JPT_MESH_NOT_DRAWN)) l->drawable_polygons++;
    l->light = (float*)calloc(mesh->corner_count ? mesh->corner_count : 1u, sizeof *l->light);
    l->features = (uint32_t*)calloc(mesh->polygon_count, sizeof *l->features);
    l->lit = (uint8_t*)calloc(mesh->polygon_count, 1);
    l->address = (uint8_t*)calloc(mesh->polygon_count, 1);
    l->seen = (uint8_t*)calloc(mesh->corner_count ? mesh->corner_count : 1u, 1);
    l->colour = (uint32_t*)calloc(mesh->corner_count ? 2u * mesh->corner_count : 2u, sizeof *l->colour);
    l->colour_ok = (uint8_t*)calloc(mesh->corner_count ? mesh->corner_count : 1u, 1);
    l->mip_asked = JPT_MESH_MIP_NONE;
    l->mip_next = l->mip_wait = 0;
    l->game_frame = 0;
    l->game_until = 0;
    return l->light && l->features && l->lit && l->address && l->seen && l->colour && l->colour_ok;
}

jpt_mesh_lighting_t* jpt_mesh_lighting_find(const jpt_mesh_lightings_t* table, uint32_t instance, uint32_t mesh) {
    if (!instance || !table->capacity) return NULL;
    for (uint32_t at = lighting_slot(table->capacity, instance, mesh); table->slots[at].instance; at = (at + 1u) & (table->capacity - 1u))
        if (table->slots[at].instance == instance && table->slots[at].mesh == mesh) return &table->slots[at];
    return NULL;
}

jpt_mesh_lighting_t* jpt_mesh_lighting_get(jpt_mesh_lightings_t* table, uint32_t world, uint32_t instance, const jpt_mesh_t* mesh) {
    jpt_mesh_lighting_t* l;
    uint32_t at;
    if (!instance || !mesh || !mesh->polygon_count) return NULL;
    if (world != table->world) {
        jpt_mesh_lightings_clear(table);
        table->world = world;
    }
    if ((table->used + 1u) * 2u > table->capacity && !lightings_grow(table)) return NULL;
    for (at = lighting_slot(table->capacity, instance, mesh->mesh);
         table->slots[at].instance && (table->slots[at].instance != instance || table->slots[at].mesh != mesh->mesh);
         at = (at + 1u) & (table->capacity - 1u)) {}
    l = &table->slots[at];
    if (l->instance) {
        if (l->corner_count == mesh->corner_count && l->polygon_count == mesh->polygon_count) return l;
        lighting_free(l);
        table->moves++;
        table->used--;
    }
    table->used++;
    if (!lighting_init(l, instance, mesh)) {
        lighting_free(l);
        table->used--;
        return NULL;
    }
    return l;
}

int jpt_mesh_eye(const float m[12], float eye[3]) {
    /* camera = A p + t with A's columns m[0..2], m[3..5], m[6..8]: the eye is A^-1 (-t). */
    const float a = m[0], b = m[3], c = m[6], d = m[1], e = m[4], f = m[7], g = m[2], h = m[5], k = m[8];
    const float c0 = e * k - f * h, c1 = f * g - d * k, c2 = d * h - e * g;
    const float det = a * c0 + b * c1 + c * c2;
    const float t[3] = { -m[9], -m[10], -m[11] };
    if (!isfinite(det) || fabsf(det) < 1.0e-20f) return 0;
    eye[0] = (c0 * t[0] + (c * h - b * k) * t[1] + (b * f - c * e) * t[2]) / det;
    eye[1] = (c1 * t[0] + (a * k - c * g) * t[1] + (c * d - a * f) * t[2]) / det;
    eye[2] = (c2 * t[0] + (b * g - a * h) * t[1] + (a * e - b * d) * t[2]) / det;
    return all_finite(eye, 3);
}

/* Every corner past the same edge of the screen the camera projects onto, origin +- |scale| on each axis, or nearer
 * than the near plane. */
static int off_screen(const jpt_mesh_t* mesh, const jpt_mesh_polygon_t* p, const jpt_mesh_screen_t* screens,
                      const jpt_mesh_camera_t* camera) {
    const float x0 = camera->origin[0] - fabsf(camera->scale[0]), x1 = camera->origin[0] + fabsf(camera->scale[0]);
    const float y0 = camera->origin[1] - fabsf(camera->scale[1]), y1 = camera->origin[1] + fabsf(camera->scale[1]);
    unsigned left = 0, right = 0, top = 0, bottom = 0, behind = 0;
    for (uint32_t c = 0; c < p->count; ++c) {
        const jpt_mesh_screen_t* v = &screens[mesh->vertices[mesh->corners[p->first + c]].point];
        if (!(v->depth >= camera->near_clip)) {
            behind++;
            continue;
        }
        left += v->x < x0;
        right += v->x > x1;
        top += v->y < y0;
        bottom += v->y > y1;
    }
    if (behind) return behind == p->count;
    return left == p->count || right == p->count || top == p->count || bottom == p->count;
}

uint32_t jpt_mesh_visible(const jpt_mesh_t* mesh, const jpt_mesh_lighting_t* lighting, const float eye[3],
                          const jpt_mesh_screen_t* screens, const jpt_mesh_camera_t* camera, uint32_t* out, uint32_t* unlit) {
    uint32_t n = 0;
    *unlit = 0;
    for (uint32_t j = 0; j < mesh->polygon_count; ++j) {
        const jpt_mesh_polygon_t* p = &mesh->polygons[j];
        const float distance = p->plane[0] * eye[0] + p->plane[1] * eye[1] + p->plane[2] * eye[2] + p->plane[3];
        if ((p->bits & JPT_MESH_NOT_DRAWN) || !(distance - JPT_MESH_PLANE_THICKNESS > 0.0f)) continue;
        if (screens && camera && off_screen(mesh, p, screens, camera)) continue;
        if (!lighting || !lighting->lit || !lighting->lit[j]) {
            (*unlit)++;
            continue;
        }
        out[n++] = j;
    }
    return n;
}

int jpt_mesh_project(const jpt_mesh_t* mesh, const float m[12], const jpt_mesh_camera_t* camera, jpt_mesh_screen_t* out) {
    const float sx = camera->scale[0], sy = camera->scale[1];
    uint32_t ahead = 0;
    for (uint32_t i = 0; i < mesh->point_count; ++i) {
        float c[3], inv;
        to_camera(m, mesh->points[i], c);
        out[i].cx = c[0];
        out[i].cz = c[2];
        out[i].depth = c[1];
        if (!(c[1] >= camera->near_clip)) {
            out[i].x = out[i].y = out[i].rhw = 0.0f;
            continue;
        }
        ahead++;
        inv = 1.0f / c[1];
        out[i].x = c[0] * (sx * inv) + camera->origin[0];
        out[i].y = c[2] * (sy * inv) + camera->origin[1];
        out[i].rhw = inv * camera->inv_z;
    }
    return ahead != 0;
}

void jpt_mesh_screen_rect(const jpt_mesh_screen_t* screens, uint32_t count, float near_clip, jpt_mesh_rect_t* out) {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f, z0 = 0.0f, z1 = 0.0f;
    int behind = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const jpt_mesh_screen_t* v = &screens[i];
        if (!(v->depth >= near_clip)) behind = 1;
        if (!i || v->x < x0) x0 = v->x;
        if (!i || v->x > x1) x1 = v->x;
        if (!i || v->y < y0) y0 = v->y;
        if (!i || v->y > y1) y1 = v->y;
        if (!i || v->depth < z0) z0 = v->depth;
        if (!i || v->depth > z1) z1 = v->depth;
    }
    out->x0 = (int32_t)floorf(x0);
    out->y0 = (int32_t)floorf(y0);
    out->x1 = (int32_t)ceilf(x1);
    out->y1 = (int32_t)ceilf(y1);
    out->near_depth = z0;
    out->far_depth = z1;
    if (behind) {
        out->x0 = out->y0 = INT32_MIN / 2;
        out->x1 = out->y1 = INT32_MAX / 2;
        out->near_depth = near_clip;
    }
}

static int rect_hit(const jpt_mesh_rect_t* s, const jpt_mesh_rect_t* drawn, int32_t margin) {
    return s->far_depth > drawn->near_depth && s->x1 + margin > drawn->x0 && s->x0 - margin < drawn->x1 &&
           s->y1 + margin > drawn->y0 && s->y0 - margin < drawn->y1;
}

int jpt_mesh_rects_hit(const jpt_mesh_rect_t* software, uint32_t count, const jpt_mesh_rect_t* drawn, int32_t margin) {
    for (uint32_t i = 0; i < count; ++i)
        if (rect_hit(&software[i], drawn, margin)) return 1;
    return 0;
}

int jpt_mesh_rect_behind(const jpt_mesh_rect_t* software, const jpt_mesh_rect_t* drawn, int32_t margin) {
    return rect_hit(software, drawn, margin) && software->near_depth >= drawn->far_depth;
}

jpt_mesh_software_t jpt_mesh_rects_relation(const jpt_mesh_rect_t* software, uint32_t count, const jpt_mesh_rect_t* drawn,
                                            int32_t margin, uint32_t* behind) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!rect_hit(&software[i], drawn, margin)) continue;
        if (!(software[i].near_depth >= drawn->far_depth)) return JPT_MESH_SOFTWARE_CROSSING;
        n++;
    }
    if (behind) *behind = n;
    return n ? JPT_MESH_SOFTWARE_BEHIND : JPT_MESH_SOFTWARE_CLEAR;
}

uint32_t jpt_mesh_mip_level(const jpt_mesh_mip_rule_t* rule, const float* texels, uint32_t count, float screen_area, float uv_area) {
    if (count <= 1u) return 0;
    if (screen_area <= rule->smallest_area || rule->use == 1u) return count - 1u;
    screen_area *= rule->threshold;
    for (uint32_t i = 0; i < count; ++i)
        if ((double)texels[i] * uv_area < screen_area) return rule->use == 2u && !i ? 1u : i;
    return count - 1u;
}

uint32_t jpt_mesh_mip_capped(uint32_t level, uint32_t count, int resident, uint32_t dim, uint32_t max_dim) {
    return !resident && level + 1u < count && (int32_t)dim > (int32_t)max_dim ? level + 1u : level;
}

int jpt_mesh_mip_ask(jpt_mesh_lighting_t* l, uint32_t missing, uint32_t frame) {
    if (missing == JPT_MESH_MIP_NONE) {
        l->mip_asked = JPT_MESH_MIP_NONE;
        return 0;
    }
    if (missing < l->mip_asked) {
        l->mip_asked = (uint8_t)missing;
        l->mip_wait = JPT_MESH_MIP_WAIT_FIRST;
    } else {
        if ((int32_t)(frame - l->mip_next) < 0) return 0;
        if (l->mip_wait < JPT_MESH_MIP_WAIT_MOST) l->mip_wait *= 2u;
    }
    l->mip_next = frame + l->mip_wait;
    return 1;
}

uint32_t jpt_mesh_mip_bound(const uint8_t* resident, uint32_t count, uint32_t want, int* held) {
    *held = 0;
    if (!count) return JPT_MESH_MIP_NONE;
    if (want >= count) want = count - 1u;
    if (resident[want]) {
        *held = 1;
        return want;
    }
    for (uint32_t m = want + 1u; m < count; ++m)
        if (resident[m]) return m;
    for (uint32_t m = want; m-- > 0;)
        if (resident[m]) return m;
    return JPT_MESH_MIP_NONE;
}

static jpt_mesh_picture_t* picture_slot(const jpt_mesh_pictures_t* table, uint32_t picture) {
    const uint32_t at = ((picture >> 2) * 2654435761u) >> 20;
    return (jpt_mesh_picture_t*)&table->slots[at & (JPT_MESH_PICTURES - 1u)];
}

void jpt_mesh_pictures_note(jpt_mesh_pictures_t* table, uint32_t picture, uint32_t texture, uint32_t level) {
    jpt_mesh_picture_t* p;
    if (!picture) return;
    p = picture_slot(table, picture);
    p->picture = picture;
    p->texture = texture;
    p->level = level;
}

const jpt_mesh_picture_t* jpt_mesh_pictures_find(const jpt_mesh_pictures_t* table, uint32_t picture) {
    const jpt_mesh_picture_t* p = picture ? picture_slot(table, picture) : NULL;
    return p && p->picture == picture ? p : NULL;
}

void jpt_mesh_pictures_forget(jpt_mesh_pictures_t* table, uint32_t picture) {
    jpt_mesh_picture_t* p = picture ? picture_slot(table, picture) : NULL;
    if (p && p->picture == picture) memset(p, 0, sizeof *p);
}

void jpt_mesh_pictures_clear(jpt_mesh_pictures_t* table) { memset(table, 0, sizeof *table); }

void jpt_mesh_polygon_areas(const jpt_mesh_t* mesh, uint32_t polygon, const jpt_mesh_screen_t* screens, float near_clip,
                            float* screen_area, float* uv_area) {
    const jpt_mesh_polygon_t* p = &mesh->polygons[polygon];
    const uint32_t n = p->count < JPT_MESH_MAX_CORNERS ? p->count : JPT_MESH_MAX_CORNERS;
    const jpt_mesh_vertex_t* v[JPT_MESH_MAX_CORNERS];
    float screen = 0.0f, uv = 0.0f;
    int behind = 0;
    for (uint32_t c = 0; c < n; ++c) {
        v[c] = &mesh->vertices[mesh->corners[p->first + c]];
        if (!(screens[v[c]->point].depth >= near_clip)) behind = 1;
    }
    for (uint32_t c = 2; c < n; ++c) {
        const jpt_mesh_screen_t *a = &screens[v[0]->point], *b = &screens[v[c - 1]->point], *d = &screens[v[c]->point];
        screen += fabsf((b->x - d->x) * (a->y - d->y) - (a->x - d->x) * (b->y - d->y));
        uv += fabsf((v[c - 1]->uv[0] - v[c]->uv[0]) * (v[0]->uv[1] - v[c]->uv[1]) -
                    (v[0]->uv[0] - v[c]->uv[0]) * (v[c - 1]->uv[1] - v[c]->uv[1]));
    }
    *screen_area = behind ? INFINITY : screen * 0.5f;
    *uv_area = uv * 0.5f;
}

void jpt_mesh_polygon_rect(const jpt_mesh_t* mesh, uint32_t polygon, const jpt_mesh_screen_t* screens, float near_clip,
                           jpt_mesh_rect_t* out) {
    const jpt_mesh_polygon_t* p = &mesh->polygons[polygon];
    jpt_mesh_screen_t corners[JPT_MESH_MAX_CORNERS];
    const uint32_t n = p->count < JPT_MESH_MAX_CORNERS ? p->count : JPT_MESH_MAX_CORNERS;
    for (uint32_t c = 0; c < n; ++c) corners[c] = screens[mesh->vertices[mesh->corners[p->first + c]].point];
    jpt_mesh_screen_rect(corners, n, near_clip, out);
}

/* A software polygon is behind every visible polygon it overlaps, in front of every one, or crosses one's depth. */
typedef enum { SIDE_NONE, SIDE_BEHIND, SIDE_FRONT, SIDE_CROSSING } side_t;

static side_t software_side(const jpt_mesh_rect_t* s, const jpt_mesh_rect_t* polygons, uint32_t count, int32_t margin) {
    int behind = 0, front = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const jpt_mesh_rect_t* p = &polygons[i];
        if (!(s->x1 + margin > p->x0 && s->x0 - margin < p->x1 && s->y1 + margin > p->y0 && s->y0 - margin < p->y1)) continue;
        if (s->near_depth >= p->far_depth) behind = 1;
        else if (s->far_depth <= p->near_depth) front = 1;
        else return SIDE_CROSSING;
    }
    return behind && front ? SIDE_CROSSING : behind ? SIDE_BEHIND : front ? SIDE_FRONT : SIDE_NONE;
}

jpt_mesh_software_t jpt_mesh_polygons_relation(const jpt_mesh_rect_t* software, uint32_t count, const jpt_mesh_rect_t* drawn,
                                               const jpt_mesh_rect_t* polygons, uint32_t polygon_count, int32_t margin,
                                               jpt_mesh_rect_t* wait) {
    const jpt_mesh_software_t whole = jpt_mesh_rects_relation(software, count, drawn, margin, NULL);
    float behind_near = 0.0f, front_far = 0.0f;
    uint32_t behind = 0, front = 0;
    if (wait) *wait = *drawn;
    if (whole != JPT_MESH_SOFTWARE_CROSSING || !polygons || !polygon_count) return whole;
    for (uint32_t i = 0; i < count; ++i) {
        const jpt_mesh_rect_t* s = &software[i];
        if (!rect_hit(s, drawn, margin)) continue;
        switch (software_side(s, polygons, polygon_count, margin)) {
        case SIDE_CROSSING: return JPT_MESH_SOFTWARE_CROSSING;
        case SIDE_BEHIND:
            if (!behind++ || s->near_depth < behind_near) behind_near = s->near_depth;
            break;
        case SIDE_FRONT:
            if (!front++ || s->far_depth > front_far) front_far = s->far_depth;
            break;
        default: break;
        }
    }
    if (!behind) return JPT_MESH_SOFTWARE_CLEAR;
    /* The depth sort must draw every polygon in front of the instance after the last one behind it, where it is drawn. */
    if (front && !(front_far < behind_near)) return JPT_MESH_SOFTWARE_CROSSING;
    if (wait) wait->far_depth = behind_near;
    return JPT_MESH_SOFTWARE_BEHIND;
}

uint32_t jpt_mesh_late_count_off(const jpt_mesh_rect_t* software, const jpt_mesh_rect_t* instances, uint32_t count,
                                 uint32_t* pending, uint32_t* ready) {
    uint32_t n = 0;
    for (uint32_t k = 0; k < count; ++k)
        if (pending[k] && jpt_mesh_rect_behind(software, &instances[k], 0) && !--pending[k]) ready[n++] = k;
    return n;
}
