#include "lift_regions.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "guest_va.h"
#include "recomp_types.h"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

#define YIELD_EVERY 0x10000u
#define UNHOOKED_WORK (1u << 24)

static int s_enabled = -1;
static lift_region_stats_t s_stats;

void lift_regions_set_enabled(int on) { s_enabled = on != 0; }
void lift_regions_stats(lift_region_stats_t* out) { *out = s_stats; }
void lift_regions_reset_stats(void) { memset(&s_stats, 0, sizeof s_stats); }

void (*lift_region_terrain_transform_hook)(void);
void (*lift_region_terrain_vertices_hook)(void);

int lift_regions_enabled(void) {
    if (s_enabled < 0) {
        const char* flag = getenv("JPT_LIFT_REGIONS");
        s_enabled = !(flag && flag[0] == '0');
    }
    return s_enabled;
}

static int declined(lift_region_kind_t kind) {
    s_stats.lifted[kind]++;
    return 0;
}

static inline uint32_t rd32(const uint8_t* m, uint32_t va) {
    uint32_t v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline double rdf(const uint8_t* m, uint32_t va) {
    float v;
    memcpy(&v, m + va, 4);
    return (double)v;
}

static inline int cells_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen) {
    return (uint32_t)(b - a) < alen || (uint32_t)(a - b) < blen;
}

static inline int touches_cells(uint32_t vertex, uint32_t area, uint32_t counter) {
    return cells_overlap(vertex + 0xCu, 8, area, 4) || cells_overlap(vertex + 0xCu, 8, counter, 4);
}

/* 0x0053A6C9: the area of a polygon as the sum, over the triangles of its fan, of the absolute cross product, kept as a
 * float in poly+0x34 after every triangle. eax = vertex count (above 2), esi = polygon, [esi+4] = array of vertex
 * pointers, vertex x at +0xC and y at +0x10. The count goes down in [ebp-8]. The lifted loop keeps its accumulator in
 * memory, so a vertex or the array that overlaps the accumulator or the counter is left to the lifted code. */
int lift_region_0053A6C9(void) {
    const lift_region_kind_t kind = LIFT_REGION_POLYGON_AREA;
    if (!lift_regions_enabled()) return declined(kind);
    const uint32_t count = g_eax, poly = g_esi, counter = g_ebp - 8u, area = poly + 0x34u;
    if (count <= 2u) return declined(kind);
    const uint32_t triangles = count - 2u;
    const int hooked = recomp_yield_hook != NULL;
    if (hooked && g_backedges >= YIELD_EVERY) return declined(kind);
    if (triangles >= (hooked ? YIELD_EVERY - g_backedges : UNHOOKED_WORK)) return declined(kind);

    const uint8_t* const m = (const uint8_t*)ADDR(0);
    const uint32_t array = rd32(m, poly + 4u);
    if (cells_overlap(area, 4, counter, 4) || cells_overlap(array, 4u * count, area, 4) ||
        cells_overlap(array, 4u * count, counter, 4))
        return declined(kind);

    const uint32_t first = rd32(m, array);
    uint32_t second = rd32(m, array + 4u), used = second;
    if (touches_cells(first, area, counter) || touches_cells(second, area, counter)) return declined(kind);
    const double fx = rdf(m, first + 0xCu), fy = rdf(m, first + 0x10u);
    double sx = rdf(m, second + 0xCu), sy = rdf(m, second + 0x10u);
    float sum;
    memcpy(&sum, m + area, 4);
    for (uint32_t k = 2; k < count; k++) {
        const uint32_t apex = rd32(m, array + 4u * k);
        if (touches_cells(apex, area, counter)) return declined(kind);
        const double ax = rdf(m, apex + 0xCu), ay = rdf(m, apex + 0x10u);
        const double cross = (fy - ay) * (sx - ax) - (fx - ax) * (sy - ay);
        sum = (float)(fabs(cross) + (double)sum);
        used = second, second = apex, sx = ax, sy = ay;
    }

    uint8_t* const w = (uint8_t*)ADDR(0);
    memcpy(w + area, &sum, 4);
    memset(w + counter, 0, 4);
    g_backedges += triangles;
    g_eax = 0;
    g_ebx = first;
    g_ecx = 4u * count;
    g_edx = array;
    g_edi = used;
    g_flag_k = FK_DEC;
    g_flag_a = 1;
    g_flag_b = 1;
    g_flag_cf = 0;
    s_stats.native[kind]++;
    s_stats.work[kind] += triangles;
    return 1;
}

#define TL_STRIDE 0x20u
#define FTOL_RETURN 0xDEAD0000u
#define FRAME_ABOVE 0xCu

typedef struct {
    uint64_t lo, hi;
} span_t;

static inline int spans_meet(span_t a, span_t b) { return a.lo < b.hi && b.lo < a.hi; }
static inline span_t cells(uint32_t at, uint32_t bytes) { return (span_t){ at, (uint64_t)at + bytes }; }

/* What a loop writes: the vertices, its frame cells and _ftol's return address. Everything it reads must be apart. */
typedef struct {
    span_t out, frame, ret;
} writes_t;

static inline int apart(const writes_t* w, span_t s) {
    return !(s.hi > 0x100000000ull || spans_meet(s, w->out) || spans_meet(s, w->frame) || spans_meet(s, w->ret));
}

static inline float rdf32(const uint8_t* m, uint32_t va) {
    float v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline uint32_t bits_of(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static inline float float_of(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static inline void wr32(uint8_t* m, uint32_t va, uint32_t v) { memcpy(m + va, &v, 4); }
static inline void wrf32(uint8_t* m, uint32_t va, float v) { memcpy(m + va, &v, 4); }

/* The engine's truncation of a float by its exponent: ((bits | 0x800000) << 8) & s >> s, s = 0x7E - (bits >> 23). */
static inline uint32_t trick(uint32_t bits) {
    const uint32_t shift = 0x7Eu - (bits >> 23);
    return (((bits | 0x800000u) << 8) & shift) >> (shift & 31u);
}

/* The fog table and constants of one loop, and the span of the globals it reads. */
typedef struct {
    uint32_t count, table, alpha_top, z_top;
    double zero, half, bias, scale, alpha_scale;
    float dx, dy;
    span_t data;
} fog_t;

typedef struct {
    uint32_t count_at, table_at, offset_at, bias_at, zero_at, half_at, alpha_scale_at, z_top_at, alpha_top_at, scale_at;
} fog_addresses_t;

static void span_add(span_t* s, uint32_t at, uint32_t bytes) {
    if (at < s->lo) s->lo = at;
    if ((uint64_t)at + bytes > s->hi) s->hi = (uint64_t)at + bytes;
}

static void fog_load(const uint8_t* m, const fog_addresses_t* a, fog_t* f) {
    f->data = (span_t){ ~0ull, 0 };
    span_add(&f->data, a->count_at, 4);
    span_add(&f->data, a->table_at, 4);
    span_add(&f->data, a->offset_at, 8);
    span_add(&f->data, a->bias_at, 4);
    span_add(&f->data, a->zero_at, 4);
    span_add(&f->data, a->half_at, 4);
    span_add(&f->data, a->alpha_scale_at, 4);
    span_add(&f->data, a->z_top_at, 4);
    span_add(&f->data, a->alpha_top_at, 4);
    span_add(&f->data, a->scale_at, 4);
    f->count = rd32(m, a->count_at);
    f->table = rd32(m, a->table_at);
    f->alpha_top = rd32(m, a->alpha_top_at);
    f->z_top = rd32(m, a->z_top_at);
    f->zero = (double)rdf32(m, a->zero_at);
    f->half = (double)rdf32(m, a->half_at);
    f->bias = (double)rdf32(m, a->bias_at);
    f->scale = (double)rdf32(m, a->scale_at);
    f->alpha_scale = (double)rdf32(m, a->alpha_scale_at);
    f->dx = rdf32(m, a->offset_at);
    f->dy = rdf32(m, a->offset_at + 4u);
}

/* The depth looked up in the fog table with linear interpolation; also leaves the scaled depth and its index. */
static inline double fog_lookup(const uint8_t* m, const fog_t* f, uint32_t depth_at, uint32_t* scaled, uint32_t* index) {
    const double depth = (double)rdf32(m, depth_at) * (double)(int32_t)f->count;
    *scaled = depth >= f->zero ? bits_of((float)depth) : 0u;
    *index = trick(*scaled);
    if (*index < f->count - 1u) {
        const double lo = (double)rdf32(m, f->table + 4u * *index), hi = (double)rdf32(m, f->table + 4u * *index + 4u);
        return (hi - lo) * ((double)float_of(*scaled) - (double)(int32_t)*index) + lo;
    }
    return (double)rdf32(m, f->table + 4u * f->count - 4u);
}

/* What the last vertex left in the loop's temporaries, and the x87 value of the last _ftol call. */
typedef struct {
    uint32_t scaled, index, fog, alpha;
    double truncated;
    int called;
} fog_last_t;

static inline void fog_alpha(const uint8_t* m, const fog_t* f, uint32_t depth_at, fog_last_t* l) {
    const double fog = fog_lookup(m, f, depth_at, &l->scaled, &l->index);
    l->fog = bits_of((float)((f->scale * f->half + f->bias) - fog * f->scale));
    if (l->fog & 0x80000000u) {
        l->alpha = 0;
    } else if (l->fog >= f->alpha_top) {
        l->alpha = 0xFF000000u;
    } else {
        l->truncated = (double)float_of(l->fog) * f->alpha_scale;
        l->alpha = (uint32_t)(int64_t)l->truncated << 24;
        l->called = 1;
    }
}

static inline void ftol_effects(uint8_t* w, uint32_t esp, const fog_last_t* l) {
    if (!l->called) return;
    wr32(w, esp - 4u, FTOL_RETURN);
    RECOMP_X87_PUSH(l->truncated);
    (void)RECOMP_X87_POP();
}

/* x and y moved by the screen offset, z clamped below 1 (and scaled), rhw, the texture coordinates. */
static inline void tl_position(uint8_t* w, const uint8_t* m, const fog_t* f, uint32_t record, uint32_t vertex, uint32_t z,
                               float z_scale, int scaled) {
    const float zc = float_of(z > f->z_top ? f->z_top : z);
    wrf32(w, record, (float)((double)f->dx + (double)rdf32(m, vertex + 0xCu)));
    wrf32(w, record + 4u, (float)((double)f->dy + (double)rdf32(m, vertex + 0x10u)));
    wrf32(w, record + 8u, scaled ? (float)((double)zc * (double)z_scale) : (float)(double)zc);
    wr32(w, record + 0xCu, z);
}

enum { TL_EXIT_COLOURED, TL_EXIT_PLAIN, TL_EXIT_PLAIN_RELOAD, TL_EXIT_588 };

/* Frame cells (offsets from ebp) of one copy of the TL vertex loop; diffuse, blend and z_object 0 mean none. */
typedef struct {
    int32_t count, zero, scaled, copy, index, fog;
    int32_t polygon;   /* cell holding the polygon from the second vertex on, or from the first without from_edi */
    int32_t flag;      /* a byte set to 1 before the loop */
    int32_t diffuse, blend, z_object;
    int32_t frame_below;
    int from_edi, out_in_esi, exit;
} tl_loop_t;

#if defined(__clang__) || defined(__GNUC__)
#define SPECIALISED static inline __attribute__((always_inline))
#else
#define SPECIALISED static __forceinline
#endif

/* The TL vertices of one polygon, last to first (32 bytes each): the fog alpha from the depth table, position, colour.
 * At the first instruction ebx = vertex count - 1 (0..127) and [polygon+4] = vertex pointers. The lifted loop keeps
 * temporaries in its frame and calls _ftol (a host override that truncates; the alpha is below 256). */
SPECIALISED int tl_fog_vertices(const tl_loop_t* L, const fog_addresses_t* a, uint32_t array) {
    const lift_region_kind_t kind = LIFT_REGION_FOG_VERTICES;
    if (!lift_regions_enabled()) return declined(kind);
    const uint32_t last = g_ebx, ebp = g_ebp, esp = g_esp;
    if (last >= 0x80u || ebp < (uint32_t)L->frame_below || (uint64_t)ebp + FRAME_ABOVE > 0x100000000ull || esp < 4u)
        return declined(kind);
    const uint32_t n = last + 1u;
    if (recomp_yield_hook != NULL && (uint64_t)g_backedges + n >= YIELD_EVERY) return declined(kind);

    const uint32_t out = L->out_in_esi ? g_esi : array;
    const uint8_t* const m = (const uint8_t*)ADDR(0);
    const writes_t zone = { cells(out, TL_STRIDE * n),
                            { (uint64_t)ebp - (uint32_t)L->frame_below, (uint64_t)ebp + FRAME_ABOVE }, cells(esp - 4u, 4) };
    fog_t f;
    fog_load(m, a, &f);
    if (spans_meet(zone.out, zone.frame) || spans_meet(zone.out, zone.ret) || spans_meet(zone.frame, zone.ret) ||
        !apart(&zone, f.data) || f.count == 0 || f.count > 0x10000u)
        return declined(kind);

    const uint32_t rest = rd32(m, ebp + (uint32_t)L->polygon);
    const span_t table = { f.table, (uint64_t)f.table + 4ull * f.count };
    if (!apart(&zone, table) || !apart(&zone, cells(rest + 4u, 4))) return declined(kind);
    const uint32_t rest_array = rd32(m, rest + 4u);
    if (!apart(&zone, (span_t){ rest_array, (uint64_t)rest_array + 4ull * n })) return declined(kind);
    uint32_t first_array = rest_array;
    if (L->from_edi) {
        if (!apart(&zone, cells(g_edi + 4u, 4))) return declined(kind);
        first_array = rd32(m, g_edi + 4u);
        if (!apart(&zone, cells(first_array + 4u * last, 4))) return declined(kind);
    }
    float z_scale = 0.0f;
    if (L->z_object) {
        const uint32_t object = rd32(m, ebp + (uint32_t)L->z_object);
        if (!apart(&zone, cells(object + 0x10u, 4))) return declined(kind);
        z_scale = rdf32(m, object + 0x10u);
    }
    uint32_t vertex[0x80];
    for (uint32_t k = 0; k < n; k++) {
        vertex[k] = rd32(m, (k ? rest_array : first_array) + 4u * (last - k));
        if (!apart(&zone, cells(vertex[k] + 4u, 0x20))) return declined(kind);
    }

    uint8_t* const w = (uint8_t*)ADDR(0);
    const uint32_t diffuse = L->diffuse ? rd32(m, ebp + (uint32_t)L->diffuse) : 0xFFFFFFFFu;
    const uint32_t blend = L->blend ? rd32(m, ebp + (uint32_t)L->blend) : 0;
    fog_last_t l = { 0 };
    uint32_t z = 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t v = vertex[k], record = out + TL_STRIDE * (last - k);
        fog_alpha(m, &f, v + 4u, &l);
        z = rd32(m, v + 0x14u);
        tl_position(w, m, &f, record, v, z, z_scale, L->z_object != 0);
        wr32(w, record + 0x10u, diffuse);
        wr32(w, record + 0x14u, blend | l.alpha);
        wr32(w, record + 0x18u, rd32(m, v + 0x1Cu));
        wr32(w, record + 0x1Cu, rd32(m, v + 0x20u));
    }
    const uint32_t v = vertex[n - 1u], u0 = rd32(m, v + 0x1Cu), v0 = rd32(m, v + 0x20u);
    wr32(w, ebp + (uint32_t)L->count, f.count);
    wr32(w, ebp + (uint32_t)L->zero, 0);
    wr32(w, ebp + (uint32_t)L->scaled, l.scaled);
    wr32(w, ebp + (uint32_t)L->copy, l.scaled);
    wr32(w, ebp + (uint32_t)L->index, l.index);
    wr32(w, ebp + (uint32_t)L->fog, l.fog);
    if (L->flag) w[ebp + (uint32_t)L->flag] = 1;
    ftol_effects(w, esp, &l);
    g_backedges += n;
    switch (L->exit) {
    case TL_EXIT_COLOURED: g_eax = l.alpha, g_ecx = blend | l.alpha, g_edx = v0; break;
    case TL_EXIT_588: g_eax = l.alpha, g_ecx = v0, g_edx = blend | l.alpha; break;
    default: g_eax = v0, g_ecx = z, g_edx = u0; break;
    }
    g_ebx = 0xFFFFFFFFu;
    g_esi = out + 8u - TL_STRIDE;
    g_edi = L->exit == TL_EXIT_PLAIN_RELOAD || L->exit == TL_EXIT_588 ? rest : v;
    g_flag_k = FK_TEST, g_flag_a = 0xFFFFFFFFu, g_flag_b = 0xFFFFFFFFu, g_flag_cf = 0;
    s_stats.native[kind]++;
    s_stats.work[kind] += n;
    return 1;
}

#define TL_ADDRESSES(scale, alpha_top, z_top)                                                                          \
    { GVA(0x00732874), GVA(0x00732878), GVA(0x007382B8), GVA(0x00645C34), GVA(0x006474D0), GVA(0x006474D4),            \
      GVA(0x0064DBCC), (z_top), (alpha_top), (scale) }

/* sub_0055B560, Gouraud: colour from the frame. */
int lift_region_0055C933(void) {
    static const tl_loop_t loop = { -0x138, -0x134, -0xC, -0xFC, -0x50, -0x1C, -0x24, -0x11, -0x18, -0x20, 0, 0x140, 0, 0,
                                    TL_EXIT_COLOURED };
    const fog_addresses_t a = TL_ADDRESSES(GVA(0x0064E734), GVA(0x0064E730), GVA(0x0064E72C));
    return tl_fog_vertices(&loop, &a, GVA(0x00738340));
}

/* sub_0055B560, flat white. */
int lift_region_0055CAC4(void) {
    static const tl_loop_t loop = { -0x128, -0x124, -0xC, -0x104, -0x4C, -0x1C, -0x24, 0, 0, 0, 0, 0x140, 0, 0,
                                    TL_EXIT_PLAIN };
    const fog_addresses_t a = TL_ADDRESSES(GVA(0x0064E734), GVA(0x0064E730), GVA(0x0064E72C));
    return tl_fog_vertices(&loop, &a, GVA(0x00738340));
}

/* sub_0055D8B0: the first polygon in edi, the next ones in [ebp-0xC]. */
int lift_region_0055DB7A(void) {
    if (lift_region_terrain_vertices_hook) lift_region_terrain_vertices_hook();
    static const tl_loop_t loop = { -0x1C, -0x18, 8, -0x14, -8, 8, -0xC, 0, 0, 0, 0, 0x20, 1, 0, TL_EXIT_PLAIN_RELOAD };
    const fog_addresses_t a = TL_ADDRESSES(GVA(0x0064E734), GVA(0x0064E730), GVA(0x0064E72C));
    return tl_fog_vertices(&loop, &a, GVA(0x00738340));
}

/* sub_005588D0: the vertices go to the stack buffer in esi, z scaled by the material. */
int lift_region_0055904E(void) {
    static const tl_loop_t loop = { -0x28, -0x24, -0x10, -0x1C, -0xC, -0x10, 8, -0x14, -8, -4, -0x20, 0x30, 1, 1,
                                    TL_EXIT_588 };
    const fog_addresses_t a = TL_ADDRESSES(GVA(0x0064E710), GVA(0x0064E70C), GVA(0x0064E708));
    return tl_fog_vertices(&loop, &a, 0);
}

typedef struct {
    double half, below_one, zero;
} channel_k_t;

/* byte * k + 0.5 truncated by exponent (negative values through 0.99999988 - v), as the lifted x87 sequence stores it. */
static inline uint32_t channel(uint8_t* w, uint32_t ebp, const channel_k_t* c, uint8_t byte, float k, int32_t tmp,
                               int32_t positive, int32_t negative) {
    const double value = (double)byte * (double)k + c->half;
    const int below = !(value >= c->zero);
    const uint32_t t = bits_of((float)(below ? c->below_one - value : value));
    wr32(w, ebp + (uint32_t)tmp, t);
    const uint32_t r = trick(t);
    wr32(w, ebp + (uint32_t)(below ? negative : positive), r);
    return below ? 0u - r : r;
}

static inline uint32_t clamp_byte_sum(uint32_t a, uint32_t b) {
    const uint32_t sum = (a & 0xFFu) + (b & 0xFFu);
    return sum > 0xFFu ? 0xFFu : sum;
}

/* sub_0055B560, lit (0x0055B931): per vertex the fog alpha, then the diffuse and specular colours from the material
 * [ebp-0x1C] as the vertex's light value [vertex+0x18] stands to its threshold [material+0x2C]. A material without its
 * table yet is left to the lifted loop, which allocates it. */
int lift_region_0055B931(void) {
    const lift_region_kind_t kind = LIFT_REGION_LIT_VERTICES;
    if (!lift_regions_enabled()) return declined(kind);
    const uint32_t last = g_esi, ebp = g_ebp, esp = g_esp;
    if (last < 3u) return declined(kind); /* at three vertices the setup costs more than the lifted loop */
    if (last >= 0x80u || ebp < 0x158u || (uint64_t)ebp + FRAME_ABOVE > 0x100000000ull || esp < 4u) return declined(kind);
    const uint32_t n = last + 1u;
    if (recomp_yield_hook != NULL && (uint64_t)g_backedges + n >= YIELD_EVERY) return declined(kind);

    const uint8_t* const m = (const uint8_t*)ADDR(0);
    const uint32_t out = GVA(0x00738348) - 8u; /* the loop addresses the vertices at +8 */
    const writes_t zone = { cells(out, TL_STRIDE * n), { (uint64_t)ebp - 0x154u, (uint64_t)ebp + FRAME_ABOVE },
                            cells(esp - 4u, 4) };
    const fog_addresses_t a = TL_ADDRESSES(GVA(0x0064E734), GVA(0x0064E730), GVA(0x0064E72C));
    const uint32_t one_at = GVA(0x00646570), below_at = GVA(0x0064C49C);
    fog_t f;
    fog_load(m, &a, &f);
    if (rd32(m, ebp - 0x18u) != last || spans_meet(zone.out, zone.frame) || spans_meet(zone.out, zone.ret) ||
        spans_meet(zone.frame, zone.ret) || !apart(&zone, f.data) || !apart(&zone, cells(one_at, 8)) ||
        !apart(&zone, cells(below_at, 4)) || f.count == 0 || f.count > 0x10000u)
        return declined(kind);

    const uint32_t polygon = rd32(m, ebp - 0x24u), material = rd32(m, ebp - 0x1Cu);
    const span_t table = { f.table, (uint64_t)f.table + 4ull * f.count };
    if (!apart(&zone, table) || !apart(&zone, cells(polygon + 4u, 4)) || !apart(&zone, cells(material, 0x58)) ||
        rd32(m, material + 0x54u) == 0)
        return declined(kind);
    const uint32_t array = rd32(m, polygon + 4u);
    if (!apart(&zone, (span_t){ array, (uint64_t)array + 4ull * n })) return declined(kind);
    uint32_t vertex[0x80];
    for (uint32_t k = 0; k < n; k++) {
        vertex[k] = rd32(m, array + 4u * (last - k));
        if (!apart(&zone, cells(vertex[k] + 4u, 0x20))) return declined(kind);
    }

    uint8_t* const w = (uint8_t*)ADDR(0);
    const channel_k_t c = { f.half, (double)rdf32(m, below_at), f.zero };
    double one_double;
    memcpy(&one_double, m + one_at, 8);
    const double one = (double)rdf32(m, GVA(0x00645C34));
    const uint8_t* const mat = m + material;
    const int32_t limit = (int32_t)rd32(m, material + 0x2Cu), span = (int32_t)(rd32(m, material + 0x14u) - (uint32_t)limit);
    const float floor_k = rdf32(m, material + 0x30u);
    fog_last_t l = { 0 };
    uint32_t v = 0, z = 0, u0 = 0, v0 = 0;
    w[ebp - 0x11u] = 1;
    for (uint32_t k = 0; k < n; k++) {
        v = vertex[k];
        const uint32_t record = out + TL_STRIDE * (last - k);
        fog_alpha(m, &f, v + 4u, &l);
        wr32(w, ebp - 0x130u, f.count);
        wr32(w, ebp - 0x12Cu, 0);
        wr32(w, ebp - 4u, v);
        wr32(w, ebp - 0xCu, l.scaled);
        wr32(w, ebp - 0x68u, l.scaled);
        wr32(w, ebp - 0x54u, l.index);
        wr32(w, ebp - 0x20u, l.alpha);

        const uint32_t light_bits = rd32(m, v + 0x18u);
        const double light = (double)float_of(light_bits), threshold = (double)limit;
        wr32(w, ebp - 0x48u, light_bits);
        wr32(w, ebp - 0x10u, (uint32_t)limit);
        uint32_t diffuse, specular;
        if (!(light > threshold)) {
            const float blend = (float)((light / threshold) * (one_double - (double)floor_k) + (double)floor_k);
            wr32(w, ebp - 0x10u, mat[8]);
            wr32(w, ebp - 0xCu, bits_of(blend));
            const uint32_t b0 = channel(w, ebp, &c, mat[8], blend, -0x10, -0xF0, -0x110);
            wr32(w, ebp - 0x10u, mat[9]);
            const uint32_t b1 = channel(w, ebp, &c, mat[9], blend, -0x10, -0x60, -0xD0);
            wr32(w, ebp - 0x10u, b1);
            wr32(w, ebp - 8u, mat[0xA]);
            const uint32_t b2 = channel(w, ebp, &c, mat[0xA], blend, -8, -0x108, -0x70);
            const float rest = (float)(one - (double)blend);
            w[ebp - 0x14Eu] = (uint8_t)b2;
            wr32(w, ebp - 0xCu, bits_of(rest));
            wr32(w, ebp - 8u, mat[4]);
            const uint32_t b3 = channel(w, ebp, &c, mat[4], rest, -8, -0xD8, -0x78);
            wr32(w, ebp - 8u, mat[5]);
            const uint32_t b4 = channel(w, ebp, &c, mat[5], rest, -8, -0x120, -0x80);
            wr32(w, ebp - 8u, mat[6]);
            const uint32_t b5 = channel(w, ebp, &c, mat[6], rest, -8, -0xE0, -0x88);
            const uint32_t low = clamp_byte_sum(b3, b0);
            w[ebp - 0x13Eu] = (uint8_t)b5;
            const uint32_t mid = clamp_byte_sum(b4, b1);
            const uint32_t high = (b5 & 0xFFu) + (b2 & 0xFFu);
            w[ebp - 0x2Au] = high > 0xFFu ? 0xFFu : (uint8_t)high;
            w[ebp - 0x2Bu] = (uint8_t)mid;
            w[ebp - 0x2Cu] = (uint8_t)low;
            w[ebp - 0x29u] = 0;
            diffuse = rd32(m, ebp - 0x2Cu);
            specular = 0;
        } else {
            const float s = (float)((light - threshold) / (double)span);
            wr32(w, ebp - 8u, (uint32_t)span);
            wr32(w, ebp - 8u, mat[8]);
            wr32(w, ebp - 0xCu, bits_of(s));
            const float t = (float)(one - (double)s);
            wr32(w, ebp - 0x10u, bits_of(t));
            const uint32_t d0 = channel(w, ebp, &c, mat[8], t, -8, -0x114, -0x90);
            wr32(w, ebp - 8u, mat[9]);
            const uint32_t d1 = channel(w, ebp, &c, mat[9], t, -8, -0xE8, -0x98);
            wr32(w, ebp - 8u, mat[0xA]);
            const uint32_t d2 = channel(w, ebp, &c, mat[0xA], t, -8, -0x118, -0xA0);
            w[ebp - 0x36u] = (uint8_t)d2;
            w[ebp - 0x37u] = (uint8_t)d1;
            w[ebp - 0x38u] = (uint8_t)d0;
            w[ebp - 0x35u] = 0;
            diffuse = rd32(m, ebp - 0x38u);
            wr32(w, ebp - 8u, mat[8]);
            const uint32_t e0 = channel(w, ebp, &c, mat[8], s, -8, -0x58, -0xA8);
            wr32(w, ebp - 0x10u, e0);
            wr32(w, ebp - 8u, mat[9]);
            const uint32_t e1 = channel(w, ebp, &c, mat[9], s, -8, -0x11C, -0xB0);
            wr32(w, ebp - 8u, mat[0xA]);
            const uint32_t e2 = channel(w, ebp, &c, mat[0xA], s, -8, -0xF8, -0xB8);
            w[ebp - 0x2Eu] = (uint8_t)e2;
            w[ebp - 0x2Fu] = (uint8_t)e1;
            w[ebp - 0x30u] = (uint8_t)e0;
            w[ebp - 0x2Du] = 0;
            specular = rd32(m, ebp - 0x30u);
        }
        z = rd32(m, v + 0x14u);
        tl_position(w, m, &f, record, v, z, 0.0f, 0);
        wr32(w, record + 0x10u, diffuse);
        u0 = rd32(m, v + 0x1Cu);
        v0 = rd32(m, v + 0x20u);
        wr32(w, record + 0x18u, u0);
        wr32(w, record + 0x14u, specular | l.alpha);
        wr32(w, record + 0x1Cu, v0);
        wr32(w, ebp - 0x18u, last - k - 1u);
    }
    ftol_effects(w, esp, &l);
    g_backedges += n;
    g_eax = 0xFFFFFFFFu, g_ebx = l.alpha, g_ecx = v0, g_edx = u0, g_edi = z;
    g_esi = out + 8u - TL_STRIDE;
    g_flag_k = FK_TEST, g_flag_a = 0xFFFFFFFFu, g_flag_b = 0xFFFFFFFFu, g_flag_cf = 0;
    s_stats.native[kind]++;
    s_stats.work[kind] += n;
    return 1;
}
