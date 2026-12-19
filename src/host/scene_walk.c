#include "scene_walk.h"

#include <math.h>
#include <string.h>

#include "continuous_3d.h"
#include "guest_abi.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <emmintrin.h>
#define SW_SSE2 1
#endif

#define AFTER_TESTS_VA GVA(0x0051A322) /* alias entry of the lifted body: the side test is done */
#define PRIORITY_LIMIT GVA(0x006634E8)
#define SHADOW_CULL GVA(0x006634F0)
#define MAIN_RENDERER GVA(0x006D2224)
#define CAMERA_XY GVA(0x0066FBB8)
#define NULL_SHAPE GVA(0x00669B90)
#define OCCLUSION_ON GVA(0x0066CC9A)
#define OCCLUSION_TESTS GVA(0x00741108)
#define BOX_TRANSFORM_VA GVA(0x00485390)
#define POLYHEDRON_SIDE_VA GVA(0x004A7310)
#define VTABLE_MESH GVA(0x0064C540)
#define VTABLE_MESH_PLANTED GVA(0x0064C818)

#define ONE_BITS 0x3F800000u
#define PARTITION_VISIBLE 0x10u
#define PARTITION_SIMPLE (PARTITION_SIMPLE_OBJECT | PARTITION_ALWAYS_FACE)
#define MAX_OCCLUDERS 1000u /* below the page the lifted alloca probes */

enum { SIDE_NONE, SIDE_INSIDE, SIDE_OUTSIDE, SIDE_INTERSECT };

/* The lifted body's frame, from its ebp. */
enum {
    F_CONTEXT = 8, F_PARTITION = 0x10, F_OCCLUDERS = 0x14, F_SIDE = 0x1C,
    F_SHAPE_TEMP = -0x34, F_OUT_SET = -0x30, F_OUT_ITEMS = -0x2C, F_RENDERER = -0x28, F_DISTANCE = -0x24,
    F_POSE = -0x54, F_BOX = -0xB4, F_TRANSFORM = -0x160, F_BOTTOM = -0x16C,
};

typedef struct {
    uint32_t shape, box, position;
    int identity; /* the position alone: no rotation, scale 1 */
    uint32_t pose;
} part_t;

typedef struct {
#ifdef SW_SSE2
    __m128d x[2], y[2], z[2];
#endif
    float m[12]; /* three edges and a corner, in camera space */
    uint32_t guest;
} box_t;

recomp_func_t scene_walk_lifted;
static scene_walk_stats_t s_stats;

void scene_walk_stats(scene_walk_stats_t* out) { *out = s_stats; }
void scene_walk_reset_stats(void) { memset(&s_stats, 0, sizeof s_stats); }

static __forceinline uint32_t rd32(uint32_t va) { return *(const uint32_t*)ADDR(va); }
static __forceinline uint8_t rd8(uint32_t va) { return *(const uint8_t*)ADDR(va); }
static __forceinline float rdf(uint32_t va) { return *(const float*)ADDR(va); }
static __forceinline void wr32(uint32_t va, uint32_t v) { *(uint32_t*)ADDR(va) = v; }

static __forceinline uint32_t bits_of(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static __forceinline float float_of(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* The answer of a thiscall method with one argument, with the guest stack at `sp`. */
static uint32_t call_one(recomp_func_t fn, uint32_t self, uint32_t argument, uint32_t sp) {
    g_esp = sp;
    PUSH32(g_esp, argument);
    PUSH32(g_esp, RECOMP_RETADDR);
    g_ecx = self;
    fn();
    g_cur_func = SCENE_WALK_VA;
    return g_eax;
}

/* The null shape's reference count takes the lifted body's decrements, and its release at zero. */
static void drop_null(uint32_t drop, uint32_t sp) {
    const uint32_t null = NULL_SHAPE, left = rd32(null + 4u) - drop;
    wr32(null + 4u, left);
    if (left) return;
    g_esp = sp;
    guest_call_virtual(null, 4u, NULL, 0, NULL);
    g_cur_func = SCENE_WALK_VA;
}

/* A partition whose shape, pose and bounding box are read without calling the game; 0 leaves it to the lifted body. */
static int known_part(uint32_t partition, uint32_t settings, part_t* p) {
    const uint32_t type = rd32(partition);
    memset(p, 0, sizeof *p);
    if (type == VTABLE_PARTITION_SPACE || type == VTABLE_PARTITION_SPACE_QUERY) {
        p->shape = NULL_SHAPE;
        p->position = partition + 0x28u;
        p->identity = type == VTABLE_PARTITION_SPACE;
        p->pose = p->identity ? p->position : partition + 0x48u;
        p->box = partition + 0x34u;
    } else if (type == VTABLE_INSTANCE || type == VTABLE_TERRAIN_OBJECT) {
        const uint32_t info = rd32(partition + 0x28u);
        const uint32_t shape = info ? rd32(info + 8u) : 0;
        uint32_t shape_type;
        if (!shape || !rd8(settings + 0x3Cu) || !rd8(settings + 0x3Du)) return 0;
        p->shape = shape;
        p->position = p->pose = partition + 0x30u;
        if (shape == NULL_SHAPE) return !rd32(partition + 0x20u);
        shape_type = rd32(shape);
        if ((shape_type != VTABLE_MESH && shape_type != VTABLE_MESH_PLANTED) || !rd32(shape + 4u)) return 0;
        p->box = shape + 0x50u;
    } else {
        return 0;
    }
    return rd32(rd32(p->box) + 0x3Cu) == BOX_TRANSFORM_VA;
}

/* CTransform3(presence, transform), 0x004CDF40, in its order of operations. */
static void presence_transform(const float p[8], const float m[12], float out[12]) {
    const double px = p[0], py = p[1], pz = p[2];
    if (bits_of(p[3]) == ONE_BITS) {
        if (bits_of(p[7]) == ONE_BITS)
            memcpy(out, m, 9 * sizeof out[0]);
        else
            for (int i = 0; i < 9; i++) out[i] = (float)((double)m[i] * p[7]);
        out[9] = (float)(((m[6] * pz + m[3] * py) + px * m[0]) + m[9]);
        out[10] = (float)(((m[7] * pz + m[4] * py) + m[1] * px) + m[10]);
        out[11] = (float)(((m[8] * pz + m[5] * py) + m[2] * px) + m[11]);
        return;
    }
    const double s = 2.0 * p[7], w = p[3], x = p[4], y = p[5], z = p[6], a = w * w - 0.5;
    const float r[9] = {
        (float)((x * x + a) * s), (float)((w * z + x * y) * s), (float)((x * z - w * y) * s),
        (float)((y * x - w * z) * s), (float)((y * y + a) * s), (float)((w * x + y * z) * s),
        (float)((w * y + x * z) * s), (float)((y * z - w * x) * s), (float)((a + z * z) * s),
    };
    for (int i = 0; i < 9; i++) {
        const float* q = r + i / 3 * 3;
        const int j = i % 3;
        out[i] = i ? (float)(((double)q[1] * m[3 + j] + (double)q[2] * m[6 + j]) + (double)q[0] * m[j])
                   : (float)(((double)q[1] * m[3] + (double)q[0] * m[0]) + (double)q[2] * m[6]);
    }
    out[9] = (float)(((py * m[3] + pz * m[6]) + px * m[0]) + m[9]);
    out[10] = (float)(((px * m[1] + py * m[4]) + pz * m[7]) + m[10]);
    out[11] = (float)((px * m[2] + py * m[5]) + (pz * m[8] + m[11]));
}

/* CBoundVolBox::tf3Box, 0x00485390. */
static void box_transform(uint32_t box, const float m[12], box_t* out) {
    const double h[3] = { rdf(box + 4u), rdf(box + 8u), rdf(box + 0xCu) };
    for (int i = 0; i < 9; i++) out->m[i] = (float)((h[i / 3] + h[i / 3]) * m[i]);
    for (int j = 0; j < 3; j++) out->m[9 + j] = (float)(((-h[2] * m[6 + j] + -h[1] * m[3 + j]) + -h[0] * m[j]) + m[9 + j]);
#ifdef SW_SSE2
    for (int i = 0; i < 2; i++) {
        const float* e = out->m + 6 * i;
        out->x[i] = _mm_set_pd(e[3], e[0]), out->y[i] = _mm_set_pd(e[4], e[1]), out->z[i] = _mm_set_pd(e[5], e[2]);
    }
#endif
}

/* The box against one plane, 0x004A7B10. SIDE_NONE: a NaN, whose sign is the compiler's choice. */
static __forceinline int plane_side(const box_t* b, uint32_t plane) {
    float e[4], reach;
    int behind;
#ifdef SW_SSE2
    const __m128d nx = _mm_set1_pd(rdf(plane)), ny = _mm_set1_pd(rdf(plane + 4u)), nz = _mm_set1_pd(rdf(plane + 8u));
    __m128d lo = _mm_add_pd(_mm_mul_pd(b->z[0], nz), _mm_add_pd(_mm_mul_pd(b->y[0], ny), _mm_mul_pd(b->x[0], nx)));
    __m128d hi = _mm_add_pd(_mm_mul_pd(b->z[1], nz), _mm_add_pd(_mm_mul_pd(b->y[1], ny), _mm_mul_pd(b->x[1], nx)));
    const __m128d d = _mm_set_pd(rdf(plane + 0xCu), -0.0); /* -0 keeps the edge's zero signed */
    const __m128 all = _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(_mm_add_pd(hi, d)));
    const unsigned signs = (unsigned)_mm_movemask_ps(all);
    if (_mm_movemask_ps(_mm_cmpunord_ps(all, all))) return SIDE_NONE;
    _mm_storeu_ps(e, all);
    behind = (int)(signs >> 3);
#else
    const double nx = rdf(plane), ny = rdf(plane + 4u), nz = rdf(plane + 8u);
    unsigned signs = 0;
    for (int i = 0; i < 4; i++) {
        double s = b->m[3 * i + 2] * nz + (b->m[3 * i + 1] * ny + b->m[3 * i] * nx);
        e[i] = (float)(i == 3 ? s + rdf(plane + 0xCu) : s);
        if (isnan(e[i])) return SIDE_NONE;
        signs |= bits_of(e[i]) >> 31 << i;
    }
    behind = (int)(signs >> 3);
#endif
    for (int i = 0; i < 3; i++)
        if ((int)(signs >> i & 1u) == behind) e[i] = 0.0f;
    reach = (float)(((double)e[0] + e[1]) + ((double)e[3] + e[2]));
    if (isnan(reach)) return SIDE_NONE;
    if ((int)(bits_of(reach) >> 31) != behind) return SIDE_INTERSECT;
    return behind ? SIDE_INSIDE : SIDE_OUTSIDE;
}

/* A volume's side test of a box (virtual 0x2C): a convex set of planes here, anything else by the game. */
static uint32_t volume_side(uint32_t volume, const box_t* b, uint32_t sp) {
    const uint32_t method = rd32(rd32(volume) + 0x2Cu);
    if (method == POLYHEDRON_SIDE_VA) {
        const uint32_t count = rd32(volume + 0x14u), planes = rd32(volume + 0x18u);
        uint32_t sides = SIDE_NONE, i;
        for (i = 0; i < count; i++) {
            const int side = plane_side(b, planes + 16u * i);
            if (side == SIDE_OUTSIDE) return SIDE_OUTSIDE;
            if (side == SIDE_NONE) break;
            sides |= (uint32_t)side;
        }
        if (i == count) return sides;
    }
    return call_one(recomp_resolve(method), volume, b->guest, sp);
}

/* 0x00630D20: 1 when an occluder hides the box; the occluders it crosses stay for its parts. */
static int occluded(const box_t* b, uint32_t ebp, uint32_t kept) {
    const uint32_t count = rd32(ebp + F_OCCLUDERS), items = rd32(ebp + F_OCCLUDERS + 4u);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t occluder = rd32(items + 4u * i), side = volume_side(rd32(occluder + 0x1Cu), b, kept);
        if (side == SIDE_INSIDE) {
            wr32(ebp + F_OUT_SET, 1);
            wr32(kept, occluder);
            return 1;
        }
        if (side == SIDE_INTERSECT) wr32(kept + 4u * n++, occluder);
    }
    wr32(ebp + F_OUT_SET, n);
    return 0;
}

static int in_range(uint32_t partition, uint32_t settings, uint32_t distance, uint32_t sp) {
    if (rd8(settings + 0x44u)) return (call_one(GSUB(0x00477A40), partition, distance, sp) & 0xFFu) != 0;
    const float reach = float_of((uint32_t)*(const uint16_t*)ADDR(partition + 8u) << 16);
    return distance < bits_of((float)((double)rdf(SHADOW_CULL) * reach));
}

static int properties_accepted(uint32_t flags, uint32_t settings) {
    const uint32_t has = (flags >> 8 & 1u) | (flags >> 12 & 2u), required = rd32(settings + 0x28u);
    return (required & has) == required && !(rd32(settings + 0x2Cu) & has);
}

void scene_walk(void) {
    static int s_entry;
    const uint32_t esp = g_esp, ebp = esp - 4u, renderer = g_ecx, ebx = g_ebx, esi = g_esi, edi = g_edi, caller_ebp = g_ebp;
    const uint32_t sp = ebp + F_BOTTOM;
    uint32_t flags, partition, settings, context, side, count, children, kept, distance;
    float pose[8], matrix[12], transform[12];
    part_t p;
    if (!s_entry && !g_alias_entry) s_entry = recomp_resolve(AFTER_TESTS_VA) ? 1 : -1;
    if (g_alias_entry || s_entry < 0 || continuous_active()) {
        scene_walk_lifted();
        return;
    }
    s_stats.calls++;
    g_cur_func = SCENE_WALK_VA;
    partition = rd32(ebp + F_PARTITION);
    flags = rd32(partition + 0x10u);
    if (!(flags & PARTITION_VISIBLE) || (int32_t)(flags << 28) >> 28 > (int32_t)rd32(PRIORITY_LIMIT)) {
        s_stats.hidden++;
        g_esp = esp + 0x1Cu;
        return;
    }
    settings = rd32(renderer);
    side = rd32(ebp + F_SIDE);
    count = rd32(ebp + F_OCCLUDERS);
    if ((flags & PARTITION_ALWAYS_FACE) || side == SIDE_OUTSIDE || count > MAX_OCCLUDERS || rd8(settings + 0x3Bu) ||
        !known_part(partition, settings, &p)) {
        s_stats.retail++;
        scene_walk_lifted();
        return;
    }
    context = rd32(ebp + F_CONTEXT);
    children = rd32(partition + 0x20u);
    {
        const double dx = (double)rdf(CAMERA_XY) - rdf(p.position), dy = (double)rdf(CAMERA_XY + 4u) - rdf(p.position + 4u);
        distance = bits_of((float)(dy * dy + dx * dx));
    }
    if (!in_range(partition, settings, distance, sp)) {
        s_stats.out_of_range++;
        goto left;
    }
    drop_null(p.shape != NULL_SHAPE, sp);
    if (p.shape != NULL_SHAPE && !properties_accepted(flags, settings)) {
        p.shape = NULL_SHAPE;
        drop_null(0, sp);
    }
    if (p.shape == NULL_SHAPE && !children) {
        s_stats.empty++;
        drop_null(1, sp);
        goto left;
    }

    if (p.identity) {
        memcpy(pose, (const void*)ADDR(p.pose), 12);
        pose[3] = pose[7] = 1.0f, pose[4] = pose[5] = pose[6] = 0.0f;
    } else {
        memcpy(pose, (const void*)ADDR(p.pose), sizeof pose);
    }
    memcpy(matrix, (const void*)ADDR(context + 0xCu), sizeof matrix);
    presence_transform(pose, matrix, transform);
    kept = sp - 4u * count;
    wr32(ebp + F_OUT_SET, count);
    if (!children && (flags & PARTITION_SIMPLE)) {
        memcpy((void*)ADDR(kept), (const void*)ADDR(rd32(ebp + F_OCCLUDERS + 4u)), 4u * count);
    } else if (side != SIDE_INSIDE || count) {
        box_t box;
        box_transform(p.box, transform, &box);
        box.guest = ebp + F_BOX;
        memcpy((void*)ADDR(box.guest), box.m, sizeof box.m);
        if (side != SIDE_INSIDE) side = volume_side(rd32(rd32(context + 8u) + 0xD0u), &box, kept);
        if (side != SIDE_OUTSIDE && rd8(OCCLUSION_ON)) {
            if (occluded(&box, ebp, kept)) side = SIDE_OUTSIDE;
            wr32(OCCLUSION_TESTS, rd32(OCCLUSION_TESTS) + 1u);
        } else {
            memcpy((void*)ADDR(kept), (const void*)ADDR(rd32(ebp + F_OCCLUDERS + 4u)), 4u * count);
        }
        if (side == SIDE_OUTSIDE && rd8(rd32(rd32(MAIN_RENDERER)) + 0x30u)) {
            s_stats.out_of_sight++;
            if (p.shape == NULL_SHAPE) drop_null(1, sp);
            goto left;
        }
    }

    s_stats.accepted++;
    if (p.shape != NULL_SHAPE) wr32(p.shape + 4u, rd32(p.shape + 4u) + 1u);
    wr32(ebp, caller_ebp);
    wr32(sp, edi);
    wr32(sp + 4u, esi);
    wr32(sp + 8u, ebx);
    wr32(ebp + F_PARTITION, p.shape);
    wr32(ebp + F_SIDE, side);
    wr32(ebp + F_SHAPE_TEMP, NULL_SHAPE);
    wr32(ebp + F_OUT_ITEMS, kept);
    wr32(ebp + F_RENDERER, renderer);
    wr32(ebp + F_DISTANCE, distance);
    memcpy((void*)ADDR(ebp + F_POSE), pose, sizeof pose);
    memcpy((void*)ADDR(ebp + F_TRANSFORM), transform, sizeof transform);
    g_ebp = ebp;
    g_esp = kept;
    g_ebx = partition;
    g_alias_entry = AFTER_TESTS_VA;
    scene_walk_lifted();
    return;

left:
    g_ebx = ebx;
    g_esi = esi;
    g_edi = edi;
    g_ebp = caller_ebp;
    g_esp = esp + 0x1Cu;
}
