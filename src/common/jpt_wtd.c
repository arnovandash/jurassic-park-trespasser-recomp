#include "jpt_wtd.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WTD_VERSION 1001u
#define WTD_ROOT_SIG_BITS 30u
#define WTD_MAX_DEPTH 15u
/* Children may share bits, so a file's size does not bound its tree; the retail levels stay under 100000 nodes. */
#define WTD_MAX_NODES (1u << 21)

typedef struct {
    const uint32_t* words;
    size_t bits;
    size_t at;
    int overrun;
} bits_t;

typedef struct {
    uint32_t dsc_index;
    uint32_t size_sig_bits;
    int32_t max_region;
} tdata_t;

typedef struct {
    int x0, y0, size;
    uint8_t flags;
    int32_t child; /* first of four, or -1 */
    int32_t v[4];
    tdata_t td;
} node_t;

typedef struct {
    int x, y;
    int32_t s, acc, wav;
    int32_t a, b; /* endpoints this vertex was predicted from, -1 for the root corners */
} vert_t;

enum { F_DIAG13 = 1, F_MIN_X = 2, F_MIN_Y = 4, F_MAX_X = 8, F_MAX_Y = 16 };

struct jpt_wtd {
    uint32_t* words;
    jpt_wtd_info_t info;
    node_t* nodes;
    size_t node_count, node_cap;
    vert_t* verts;
    size_t vert_count, vert_cap;
    int32_t* slots; /* open-addressed vertex index by position */
    size_t slot_cap;
    int32_t root_coef;
};

static uint32_t read_bits(bits_t* b, unsigned count) {
    uint32_t out = 0;
    if (!count) return 0;
    if (b->at + count > b->bits) {
        b->overrun = 1;
        b->at = b->bits;
        return 0;
    }
    while (count) {
        const unsigned bit = 31u - (unsigned)(b->at & 31u);
        const unsigned take = count < bit + 1u ? count : bit + 1u;
        const uint32_t word = b->words[b->at >> 5] >> (bit + 1u - take);
        out = take == 32u ? word : (out << take) | (word & ((1u << take) - 1u));
        count -= take;
        b->at += take;
    }
    return out;
}

static unsigned log2u(uint32_t v) {
    unsigned n = 0;
    while (v >>= 1) n++;
    return n;
}

static int32_t floor_shift(int32_t v, unsigned n) { return v >= 0 ? v >> n : ~((~v) >> n); }
static int32_t predict(int32_t a, int32_t b) { return floor_shift(a + b + 1, 1); }
static int32_t lift(int32_t v) { return floor_shift(v + 4, 3); }

static int32_t from_significance(uint32_t v) {
    const int32_t m = (int32_t)(v >> 1);
    return (v & 1u) ? -m : m;
}

static void td_read(bits_t* b, tdata_t* td, const tdata_t* parent) {
    const unsigned size_bits = parent ? parent->size_sig_bits : WTD_ROOT_SIG_BITS;
    const unsigned region_bits = parent ? log2u((uint32_t)parent->max_region) + 1u : WTD_ROOT_SIG_BITS;
    if (size_bits && read_bits(b, 1)) {
        const uint32_t branch = read_bits(b, size_bits);
        td->size_sig_bits = log2u(branch) + 1u;
        td->max_region = (int32_t)read_bits(b, region_bits);
        b->at += (log2u((uint32_t)td->max_region) + 2u) * 3u;
        if (b->at > b->bits) b->overrun = 1;
    } else {
        td->size_sig_bits = 0;
        td->max_region = 0;
    }
    td->dsc_index = (uint32_t)b->at;
}

static void td_child(bits_t* b, const tdata_t* parent, int dsc, tdata_t* td) {
    b->at = parent->dsc_index;
    if (parent->max_region)
        for (int i = 0; i < dsc && !b->overrun; i++) {
            const size_t start = b->at;
            if (read_bits(b, 1)) {
                const uint32_t branch = read_bits(b, parent->size_sig_bits);
                b->at = start + branch;
                if (b->at > b->bits) b->overrun = 1;
            }
        }
    td_read(b, td, parent);
}

static void td_wavelets(bits_t* b, const tdata_t* td, int32_t w[3]) {
    const unsigned n = log2u((uint32_t)td->max_region) + 2u;
    w[0] = w[1] = w[2] = 0;
    if (!td->max_region || td->dsc_index < n * 3u) return;
    b->at = td->dsc_index - n * 3u;
    for (int i = 0; i < 3; i++) w[i] = from_significance(read_bits(b, n));
}

static size_t slot_of(const jpt_wtd_t* t, int x, int y) {
    uint64_t h = ((uint64_t)(uint32_t)x * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)(uint32_t)y * 0xC2B2AE3D27D4EB4Full);
    return (size_t)(h ^ (h >> 29)) & (t->slot_cap - 1u);
}

static int32_t vert_find(const jpt_wtd_t* t, int x, int y) {
    for (size_t s = slot_of(t, x, y);; s = (s + 1u) & (t->slot_cap - 1u)) {
        const int32_t i = t->slots[s];
        if (i < 0) return -1;
        if (t->verts[i].x == x && t->verts[i].y == y) return i;
    }
}

static int grow_slots(jpt_wtd_t* t) {
    const size_t cap = t->slot_cap ? t->slot_cap * 2u : 4096u;
    int32_t* slots = (int32_t*)malloc(cap * sizeof *slots);
    if (!slots) return 0;
    memset(slots, 0xFF, cap * sizeof *slots);
    free(t->slots);
    t->slots = slots;
    t->slot_cap = cap;
    for (size_t i = 0; i < t->vert_count; i++) {
        size_t s = slot_of(t, t->verts[i].x, t->verts[i].y);
        while (t->slots[s] >= 0) s = (s + 1u) & (cap - 1u);
        t->slots[s] = (int32_t)i;
    }
    return 1;
}

static int32_t vert_get(jpt_wtd_t* t, int x, int y, int32_t a, int32_t b) {
    int32_t i = vert_find(t, x, y);
    size_t s;
    if (i >= 0) return i;
    if ((t->vert_count + 1u) * 2u > t->slot_cap && !grow_slots(t)) return -1;
    if (t->vert_count == t->vert_cap) {
        const size_t cap = t->vert_cap ? t->vert_cap * 2u : 1024u;
        vert_t* v = (vert_t*)realloc(t->verts, cap * sizeof *v);
        if (!v) return -1;
        t->verts = v;
        t->vert_cap = cap;
    }
    i = (int32_t)t->vert_count++;
    memset(&t->verts[i], 0, sizeof t->verts[i]);
    t->verts[i].x = x;
    t->verts[i].y = y;
    t->verts[i].a = a;
    t->verts[i].b = b;
    for (s = slot_of(t, x, y); t->slots[s] >= 0; s = (s + 1u) & (t->slot_cap - 1u)) {}
    t->slots[s] = i;
    return i;
}

static int32_t node_add(jpt_wtd_t* t) {
    if (t->node_count >= WTD_MAX_NODES) return -1;
    if (t->node_count == t->node_cap) {
        const size_t cap = t->node_cap ? t->node_cap * 2u : 1024u;
        node_t* n = (node_t*)realloc(t->nodes, cap * sizeof *n);
        if (!n) return -1;
        t->nodes = n;
        t->node_cap = cap;
    }
    memset(&t->nodes[t->node_count], 0, sizeof t->nodes[0]);
    t->nodes[t->node_count].child = -1;
    return (int32_t)t->node_count++;
}

/* The 0-disc wavelet's update of the four corners, reflected at the minimum borders. */
static void corner_sums(uint8_t f, const int32_t w[3], int32_t c[4]) {
    c[0] = w[0] + w[2];
    c[1] = w[0];
    c[2] = 0;
    c[3] = w[2];
    if (f & F_DIAG13) {
        c[1] += w[1];
        c[3] += w[1];
    } else {
        c[0] += w[1];
        c[2] += w[1];
    }
    if (f & F_MIN_X) {
        c[0] += w[0];
        if (f & F_DIAG13) c[3] += w[1];
        else c[0] += w[1];
    }
    if (f & F_MIN_Y) {
        c[0] += w[2];
        if (f & F_DIAG13) c[1] += w[1];
        else c[0] += w[1];
    }
    if ((f & F_MIN_X) && (f & F_MIN_Y)) c[0] += w[1];
}

static uint8_t child_flags(uint8_t parent, int rel) {
    const int min_x = ((rel - 1) & 3) >= 2, min_y = rel < 2;
    uint8_t mask = (uint8_t)((min_x ? F_MIN_X : F_MAX_X) | (min_y ? F_MIN_Y : F_MAX_Y));
    return (uint8_t)((parent & mask) | ((rel & 1) ? F_DIAG13 : 0));
}

static int decode(jpt_wtd_t* t, bits_t* b) {
    int32_t* level = NULL;
    int32_t* next = NULL;
    size_t level_count = 1, next_count = 0, level_cap = 1024;
    int ok = 1;
    const int q = t->info.quad_size, x0 = t->info.quad_x0, y0 = t->info.quad_y0;
    const int corner[4][2] = { { x0, y0 }, { x0 + q, y0 }, { x0 + q, y0 + q }, { x0, y0 + q } };
    int32_t root = node_add(t);
    if (root < 0 || !grow_slots(t)) return 0;
    t->nodes[root].size = q;
    t->nodes[root].x0 = x0;
    t->nodes[root].y0 = y0;
    t->nodes[root].flags = F_MIN_X | F_MIN_Y | F_MAX_X | F_MAX_Y;
    for (int i = 0; i < 4; i++) {
        const int32_t v = vert_get(t, corner[i][0], corner[i][1], -1, -1);
        if (v < 0) return 0;
        t->verts[v].s = t->root_coef;
        t->nodes[root].v[i] = v;
    }
    td_read(b, &t->nodes[root].td, NULL);
    level = (int32_t*)malloc(level_cap * sizeof *level);
    next = (int32_t*)malloc(level_cap * sizeof *next);
    if (!level || !next) ok = 0;
    if (ok) level[0] = root;
    for (unsigned depth = 0; ok && level_count && !b->overrun; depth++) {
        if (depth >= WTD_MAX_DEPTH) {
            ok = 0;
            break;
        }
        t->info.depth = depth;
        next_count = 0;
        for (size_t i = 0; i < level_count; i++) {
            node_t* n = &t->nodes[level[i]];
            int32_t w[3], c[4];
            if (!n->td.max_region || n->size < 2) continue;
            td_wavelets(b, &n->td, w);
            corner_sums(n->flags, w, c);
            for (int k = 0; k < 4; k++) t->verts[n->v[k]].acc += c[k];
        }
        for (size_t i = 0; i < level_count; i++) {
            const node_t* n = &t->nodes[level[i]];
            if (!n->td.max_region || n->size < 2) continue;
            for (int k = 0; k < 4; k++) {
                vert_t* v = &t->verts[n->v[k]];
                v->s -= lift(v->acc);
                v->acc = 0;
            }
        }
        for (size_t i = 0; i < level_count; i++) {
            const node_t* n = &t->nodes[level[i]];
            if (!n->td.max_region || n->size < 2) continue;
            if (n->flags & F_MAX_X) {
                t->verts[n->v[1]].s = t->verts[n->v[0]].s;
                t->verts[n->v[2]].s = t->verts[n->v[3]].s;
            }
            if (n->flags & F_MAX_Y) {
                t->verts[n->v[2]].s = t->verts[n->v[1]].s;
                t->verts[n->v[3]].s = t->verts[n->v[0]].s;
            }
        }
        {
            const size_t first_new = t->vert_count;
            for (size_t i = 0; ok && i < level_count; i++) {
                const int32_t id = level[i];
                int32_t w[3], mid[5], cv[4];
                int h, cx, cy;
                uint8_t flags;
                tdata_t td;
                if (!t->nodes[id].td.max_region || t->nodes[id].size < 2) continue;
                td = t->nodes[id].td;
                flags = t->nodes[id].flags;
                memcpy(cv, t->nodes[id].v, sizeof cv);
                h = t->nodes[id].size / 2;
                cx = t->nodes[id].x0 + h;
                cy = t->nodes[id].y0 + h;
                td_wavelets(b, &td, w);
                mid[0] = vert_get(t, cx, t->nodes[id].y0, cv[0], cv[1]);
                mid[1] = vert_get(t, t->nodes[id].x0 + 2 * h, cy, cv[1], cv[2]);
                mid[2] = vert_get(t, cx, t->nodes[id].y0 + 2 * h, cv[2], cv[3]);
                mid[3] = vert_get(t, t->nodes[id].x0, cy, cv[3], cv[0]);
                mid[4] = (flags & F_DIAG13) ? vert_get(t, cx, cy, cv[1], cv[3]) : vert_get(t, cx, cy, cv[0], cv[2]);
                for (int k = 0; k < 5; k++)
                    if (mid[k] < 0) ok = 0;
                if (!ok) break;
                t->verts[mid[0]].wav = w[0];
                t->verts[mid[4]].wav = w[1];
                t->verts[mid[3]].wav = w[2];
                if (next_count + 4u > level_cap) {
                    const size_t cap = level_cap * 2u;
                    int32_t* grown_next = (int32_t*)realloc(next, cap * sizeof *next);
                    int32_t* grown_level = grown_next ? (int32_t*)realloc(level, cap * sizeof *level) : NULL;
                    if (grown_next) next = grown_next;
                    if (!grown_level) {
                        ok = 0;
                        break;
                    }
                    level = grown_level;
                    level_cap = cap;
                }
                for (int rel = 0; rel < 4; rel++) {
                    const int32_t c = node_add(t);
                    node_t* child;
                    if (c < 0) {
                        ok = 0;
                        break;
                    }
                    if (rel == 0) t->nodes[id].child = c;
                    child = &t->nodes[c];
                    child->size = h;
                    child->x0 = t->nodes[id].x0 + ((rel == 1 || rel == 2) ? h : 0);
                    child->y0 = t->nodes[id].y0 + (rel >= 2 ? h : 0);
                    child->flags = child_flags(flags, rel);
                    child->v[rel] = cv[rel];
                    child->v[(rel + 1) & 3] = mid[rel];
                    child->v[(rel + 2) & 3] = mid[4];
                    child->v[(rel + 3) & 3] = mid[(rel + 3) & 3];
                    td_child(b, &td, rel, &child->td);
                    next[next_count++] = c;
                }
            }
            for (size_t i = first_new; ok && i < t->vert_count; i++) {
                vert_t* v = &t->verts[i];
                v->s = predict(t->verts[v->a].s, t->verts[v->b].s) + v->wav;
            }
        }
        {
            int32_t* swap = level;
            level = next;
            next = swap;
            level_count = next_count;
        }
    }
    free(level);
    free(next);
    return ok && !b->overrun;
}

jpt_wtd_t* jpt_wtd_open(const uint8_t* bytes, size_t size, char* problem, size_t problem_cap) {
    jpt_wtd_t* t;
    bits_t b;
    uint8_t mapping[76];
    float f[19];
    int32_t ints[4];
    if (problem && problem_cap) problem[0] = 0;
    if (!bytes || size < 96u || size > (64u << 20)) {
        if (problem) snprintf(problem, problem_cap, "terrain file size %zu is out of range", size);
        return NULL;
    }
    t = (jpt_wtd_t*)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->words = (uint32_t*)calloc((size + 3u) / 4u, 4u);
    if (!t->words) {
        free(t);
        return NULL;
    }
    for (size_t i = 0; i < size; i++) t->words[i >> 2] |= (uint32_t)bytes[i] << ((i & 3u) * 8u);
    b.words = t->words;
    b.bits = ((size + 3u) / 4u) * 32u;
    b.at = 0;
    b.overrun = 0;
    if (read_bits(&b, 16) != WTD_VERSION) {
        if (problem) snprintf(problem, problem_cap, "unknown terrain data version");
        jpt_wtd_close(t);
        return NULL;
    }
    t->info.nodes = read_bits(&b, 32);
    t->info.vertices = read_bits(&b, 32);
    t->root_coef = (int32_t)read_bits(&b, 32);
    for (size_t i = 0; i < sizeof mapping; i++) mapping[i] = (uint8_t)read_bits(&b, 8);
    memcpy(ints, mapping, sizeof ints);
    memcpy(f, mapping, sizeof f);
    t->info.quad_x0 = ints[0];
    t->info.quad_y0 = ints[1];
    t->info.quad_size = ints[2];
    t->info.world_x0 = f[4];
    t->info.world_y0 = f[5];
    t->info.world_w = f[6];
    t->info.world_h = f[7];
    memcpy(t->info.quad_to_world, f + 8, sizeof t->info.quad_to_world);
    memcpy(t->info.world_to_quad, f + 12, sizeof t->info.world_to_quad);
    t->info.coef_to_world = f[17];
    if (ints[2] < 2 || ints[2] != ints[3] || (ints[2] & (ints[2] - 1)) || !isfinite(f[17]) || !isfinite(f[12]) || !isfinite(f[14])) {
        if (problem) snprintf(problem, problem_cap, "terrain mapping is not a power-of-two square");
        jpt_wtd_close(t);
        return NULL;
    }
    if (!decode(t, &b)) {
        if (problem) snprintf(problem, problem_cap, "terrain wavelet data is truncated or malformed");
        jpt_wtd_close(t);
        return NULL;
    }
    t->info.decoded_nodes = (unsigned)t->node_count;
    t->info.decoded_vertices = (unsigned)t->vert_count;
    return t;
}

void jpt_wtd_close(jpt_wtd_t* t) {
    if (!t) return;
    free(t->words);
    free(t->nodes);
    free(t->verts);
    free(t->slots);
    free(t);
}

void jpt_wtd_describe(const jpt_wtd_t* t, jpt_wtd_info_t* info) {
    if (t && info) *info = t->info;
}

static float plane(const float c[4], int diag13, float u, float v) {
    if (!diag13) {
        if (u >= v) return c[0] + u * (c[1] - c[0]) + v * (c[2] - c[1]);
        return c[0] + v * (c[3] - c[0]) + u * (c[2] - c[3]);
    }
    if (u + v <= 1.0f) return c[0] + u * (c[1] - c[0]) + v * (c[3] - c[0]);
    return c[2] + (1.0f - u) * (c[3] - c[2]) + (1.0f - v) * (c[1] - c[2]);
}

/* A leaf whose neighbour subdivided carries that neighbour's edge vertices: refine it without wavelets until none remain. */
static float leaf_height(const jpt_wtd_t* t, int x0, int y0, int size, uint8_t flags, const int32_t c[4], float qx, float qy) {
    const int h = size / 2;
    int32_t edge[4], center;
    float cf[4];
    int has = 0;
    if (size >= 2) {
        const int xs[4] = { x0 + h, x0 + size, x0 + h, x0 }, ys[4] = { y0, y0 + h, y0 + size, y0 + h };
        for (int k = 0; k < 4; k++) {
            const int32_t i = vert_find(t, xs[k], ys[k]);
            edge[k] = i >= 0 ? t->verts[i].s : predict(c[k], c[(k + 1) & 3]);
            has |= i >= 0;
        }
    }
    if (has) {
        const int right = qx >= (float)(x0 + h), top = qy >= (float)(y0 + h);
        const int rel = top ? (right ? 2 : 3) : (right ? 1 : 0);
        int32_t cc[4];
        center = (flags & F_DIAG13) ? predict(c[1], c[3]) : predict(c[0], c[2]);
        cc[rel] = c[rel];
        cc[(rel + 1) & 3] = edge[rel];
        cc[(rel + 2) & 3] = center;
        cc[(rel + 3) & 3] = edge[(rel + 3) & 3];
        return leaf_height(t, x0 + (right ? h : 0), y0 + (top ? h : 0), h, child_flags(flags, rel), cc, qx, qy);
    }
    for (int k = 0; k < 4; k++) cf[k] = (float)c[k];
    return plane(cf, flags & F_DIAG13, (qx - (float)x0) / (float)size, (qy - (float)y0) / (float)size);
}

typedef struct {
    const jpt_wtd_t* t;
    jpt_wtd_mesh_t* m;
    uint32_t point_cap, index_cap;
    uint32_t* ring;
    uint32_t ring_count, ring_cap;
    int ok;
} mesh_build_t;

static void mesh_index(mesh_build_t* b, uint32_t i) {
    if (!b->ok) return;
    if (b->m->index_count == b->index_cap) {
        const uint32_t cap = b->index_cap ? b->index_cap * 2u : 65536u;
        uint32_t* grown = (uint32_t*)realloc(b->m->indices, (size_t)cap * sizeof *grown);
        if (!grown) {
            b->ok = 0;
            return;
        }
        b->m->indices = grown;
        b->index_cap = cap;
    }
    b->m->indices[b->m->index_count++] = i;
}

static uint32_t mesh_point(mesh_build_t* b, int qx, int qy, int32_t s) {
    const jpt_wtd_info_t* in = &b->t->info;
    jpt_wtd_point_t* p;
    if (!b->ok) return 0;
    if (b->m->point_count == b->point_cap) {
        const uint32_t cap = b->point_cap * 2u;
        jpt_wtd_point_t* grown = (jpt_wtd_point_t*)realloc(b->m->points, (size_t)cap * sizeof *grown);
        jpt_wtd_quad_t* grown_quad = grown ? (jpt_wtd_quad_t*)realloc(b->m->quad, (size_t)cap * sizeof *grown_quad) : NULL;
        if (grown) b->m->points = grown;
        if (!grown_quad) {
            b->ok = 0;
            return 0;
        }
        b->m->quad = grown_quad;
        b->point_cap = cap;
    }
    b->m->quad[b->m->point_count].x = qx;
    b->m->quad[b->m->point_count].y = qy;
    b->m->quad[b->m->point_count].s = s;
    p = &b->m->points[b->m->point_count];
    p->x = (float)qx * in->quad_to_world[0] + in->quad_to_world[1];
    p->y = (float)qy * in->quad_to_world[2] + in->quad_to_world[3];
    p->z = (float)s * in->coef_to_world;
    return b->m->point_count++;
}

static void ring_push(mesh_build_t* b, uint32_t i) {
    if (!b->ok) return;
    if (b->ring_count == b->ring_cap) {
        const uint32_t cap = b->ring_cap ? b->ring_cap * 2u : 64u;
        uint32_t* grown = (uint32_t*)realloc(b->ring, (size_t)cap * sizeof *grown);
        if (!grown) {
            b->ok = 0;
            return;
        }
        b->ring = grown;
        b->ring_cap = cap;
    }
    b->ring[b->ring_count++] = i;
}

/* Vertices strictly inside an edge exist only where a neighbour subdivided, so each one implies its segment's midpoint. */
static void ring_edge(mesh_build_t* b, int ax, int ay, int bx, int by) {
    const int mx = (ax + bx) / 2, my = (ay + by) / 2;
    int32_t v;
    if (abs(bx - ax) + abs(by - ay) < 2) return;
    v = vert_find(b->t, mx, my);
    if (v < 0) return;
    ring_edge(b, ax, ay, mx, my);
    ring_push(b, (uint32_t)v);
    ring_edge(b, mx, my, bx, by);
}

static void mesh_leaf(mesh_build_t* b, const node_t* n) {
    const int xs[4] = { n->x0, n->x0 + n->size, n->x0 + n->size, n->x0 };
    const int ys[4] = { n->y0, n->y0, n->y0 + n->size, n->y0 + n->size };
    const int32_t* c = n->v;
    b->ring_count = 0;
    for (int k = 0; k < 4; k++) {
        ring_push(b, (uint32_t)c[k]);
        ring_edge(b, xs[k], ys[k], xs[(k + 1) & 3], ys[(k + 1) & 3]);
    }
    if (!b->ok) return;
    if (b->ring_count == 4) {
        static const int diag02[6] = { 0, 1, 2, 0, 2, 3 }, diag13[6] = { 0, 1, 3, 1, 2, 3 };
        const int* tri = (n->flags & F_DIAG13) ? diag13 : diag02;
        for (int k = 0; k < 6; k++) mesh_index(b, (uint32_t)c[tri[k]]);
        return;
    }
    {
        const vert_t* v = b->t->verts;
        const int32_t s = (n->flags & F_DIAG13) ? predict(v[c[1]].s, v[c[3]].s) : predict(v[c[0]].s, v[c[2]].s);
        const uint32_t centre = mesh_point(b, n->x0 + n->size / 2, n->y0 + n->size / 2, s);
        for (uint32_t k = 0; k < b->ring_count && b->ok; k++) {
            mesh_index(b, centre);
            mesh_index(b, b->ring[k]);
            mesh_index(b, b->ring[(k + 1) % b->ring_count]);
        }
    }
}

static void mesh_node(mesh_build_t* b, int32_t id) {
    const node_t* n = &b->t->nodes[id];
    jpt_wtd_mesh_node_t* out = &b->m->nodes[id];
    out->x0 = n->x0;
    out->y0 = n->y0;
    out->size = n->size;
    out->child = n->child;
    out->first = b->m->index_count;
    if (n->child >= 0)
        for (int k = 0; k < 4 && b->ok; k++) mesh_node(b, n->child + k);
    else
        mesh_leaf(b, n);
    out->count = b->m->index_count - out->first;
}

int jpt_wtd_mesh(const jpt_wtd_t* t, jpt_wtd_mesh_t* out) {
    mesh_build_t b;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!t || !t->node_count || t->vert_count > 0x7FFFFFFFu) return 0;
    memset(&b, 0, sizeof b);
    b.t = t;
    b.m = out;
    b.ok = 1;
    b.point_cap = (uint32_t)t->vert_count + (uint32_t)t->vert_count / 4u + 16u;
    out->points = (jpt_wtd_point_t*)malloc((size_t)b.point_cap * sizeof *out->points);
    out->quad = (jpt_wtd_quad_t*)malloc((size_t)b.point_cap * sizeof *out->quad);
    out->nodes = (jpt_wtd_mesh_node_t*)calloc(t->node_count, sizeof *out->nodes);
    if (!out->points || !out->quad || !out->nodes) b.ok = 0;
    for (size_t i = 0; b.ok && i < t->vert_count; i++) mesh_point(&b, t->verts[i].x, t->verts[i].y, t->verts[i].s);
    out->node_count = (uint32_t)t->node_count;
    if (b.ok) mesh_node(&b, 0);
    free(b.ring);
    if (!b.ok) {
        jpt_wtd_mesh_free(out);
        return 0;
    }
    return 1;
}

int32_t jpt_wtd_mesh_node(const jpt_wtd_mesh_t* m, int x0, int y0, int size) {
    int32_t id = 0;
    if (!m || !m->node_count) return -1;
    for (;;) {
        const jpt_wtd_mesh_node_t* n = &m->nodes[id];
        int h;
        if (x0 < n->x0 || y0 < n->y0 || x0 >= n->x0 + n->size || y0 >= n->y0 + n->size || size > n->size) return -1;
        if (n->x0 == x0 && n->y0 == y0 && n->size == size) return id;
        if (n->child < 0) return -1;
        h = n->size / 2;
        id = n->child + (y0 >= n->y0 + h ? (x0 >= n->x0 + h ? 2 : 3) : (x0 >= n->x0 + h ? 1 : 0));
    }
}

void jpt_wtd_mesh_free(jpt_wtd_mesh_t* m) {
    if (!m) return;
    free(m->points);
    free(m->quad);
    free(m->indices);
    free(m->nodes);
    memset(m, 0, sizeof *m);
}

int jpt_wtd_height(const jpt_wtd_t* t, float x, float y, float* z) {
    const node_t* n;
    float qx, qy;
    int32_t c[4];
    if (!t || !z || !t->node_count) return 0;
    qx = x * t->info.world_to_quad[0] + t->info.world_to_quad[1];
    qy = y * t->info.world_to_quad[2] + t->info.world_to_quad[3];
    n = &t->nodes[0];
    if (!(qx >= (float)n->x0 && qy >= (float)n->y0 && qx <= (float)(n->x0 + n->size) && qy <= (float)(n->y0 + n->size))) return 0;
    while (n->child >= 0) {
        const int h = n->size / 2, right = qx >= (float)(n->x0 + h), top = qy >= (float)(n->y0 + h);
        n = &t->nodes[n->child + (top ? (right ? 2 : 3) : (right ? 1 : 0))];
    }
    for (int k = 0; k < 4; k++) c[k] = t->verts[n->v[k]].s;
    *z = leaf_height(t, n->x0, n->y0, n->size, n->flags, c, qx, qy) * t->info.coef_to_world;
    return 1;
}
