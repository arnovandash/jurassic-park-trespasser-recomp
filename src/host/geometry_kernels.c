#include "geometry_kernels.h"

#include <string.h>

#include "lift_regions.h"
#include "polygon_partition.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define GK_X86 1
#include <immintrin.h>
#endif

/* MSVC cannot give one function an AVX target: its x86 host keeps the SSE2 kernel. */
#if defined(GK_X86) && (defined(__clang__) || defined(__GNUC__))
#define GK_AVX 1
#endif

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

#define YIELD_EVERY 0x10000u
#define MOST_POINTS 0x10000u
#define MOST_TRIANGLES 0x10000u
#define CALL_RETURN 0xDEAD0000u
#define SCALE_VA GVA(0x00647A30)

/* The transform's frame: from the outcode callee's locals up to the five arguments. */
#define FRAME_BELOW 0x44u
#define FRAME_ABOVE 0x18u

recomp_func_t mesh_points_lifted;

static geometry_stats_t s_stats;
static int s_level = -1;

void geometry_kernels_stats(geometry_stats_t* out) { *out = s_stats; }
void geometry_kernels_reset_stats(void) { memset(&s_stats, 0, sizeof s_stats); }

int geometry_kernels_best_level(void) {
#if defined(GK_AVX)
    return polygon_partition_best_level() == POLYGON_PARTITION_AVX2 ? GEOMETRY_AVX : GEOMETRY_SSE2;
#elif defined(GK_X86)
    return GEOMETRY_SSE2;
#else
    return GEOMETRY_SCALAR;
#endif
}

void geometry_kernels_set_level(int level) {
    const int best = geometry_kernels_best_level();
    s_level = level < 0 ? 0 : level > best ? best : level;
}

static int level(void) {
    if (s_level < 0) geometry_kernels_set_level(GEOMETRY_AVX);
    return s_level;
}

static inline uint32_t rd32(const uint8_t* m, uint32_t va) {
    uint32_t v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline float rdf(const uint8_t* m, uint32_t va) {
    float v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline void wr32(uint8_t* m, uint32_t va, uint32_t v) { memcpy(m + va, &v, 4); }

static inline uint32_t bits_of(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static inline int is_finite_bits(uint32_t u) { return (u & 0x7F800000u) != 0x7F800000u; }

static inline int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) { return a < b + blen && b < a + alen; }

/* The outcode's six distances, stored as floats; only their signs make the code. */
typedef struct {
    float left, right, bottom, top, near_side, far_side;
} sides_t;

static inline sides_t sides_of(double x, double y, double z, double scale, double near_at, double far_at) {
    const double a = y * scale;
    sides_t s;
    s.left = (float)(a - (-x - y));
    s.right = (float)(a - (x - y));
    s.bottom = (float)(a - (-z - y));
    s.top = (float)(a - (z - y));
    s.near_side = (float)(near_at * scale - (near_at - y));
    s.far_side = (float)(far_at * scale - (y - far_at));
    return s;
}

static inline uint32_t code_of(const sides_t* s) {
    return (bits_of(s->near_side) >> 31) << 5 | (bits_of(s->far_side) >> 31) << 4 | (bits_of(s->bottom) >> 31) << 3 |
           (bits_of(s->top) >> 31) << 2 | (bits_of(s->right) >> 31) << 1 | bits_of(s->left) >> 31;
}

typedef struct {
    double m[12];
    double scale, near_at, far_at;
} view_t;

/* One point, in the addition order of the path it belongs to. */
static inline void transform(const view_t* v, int clipping, double px, double py, double pz, float out[3]) {
    const double* m = v->m;
    out[0] = (float)(((px * m[0] + py * m[3]) + m[6] * pz) + m[9]);
    if (clipping) {
        out[1] = (float)(((px * m[1] + m[7] * pz) + m[4] * py) + m[10]);
        out[2] = (float)(((m[8] * pz + m[5] * py) + m[2] * px) + m[11]);
    } else {
        out[1] = (float)(((px * m[1] + m[4] * py) + m[7] * pz) + m[10]);
        out[2] = (float)(((m[5] * py + px * m[2]) + m[8] * pz) + m[11]);
    }
}

/* Writes each 16-byte output vertex: the code (clipping only; kept otherwise) and the camera-space point. Returns zero
 * for a non-finite coordinate: only the lifted code defines the payload and sign of the NaNs it leads to. */
static int points_scalar(const view_t* v, int clipping, const uint8_t* in, uint8_t* out, uint32_t n) {
    int ordinary = 1;
    for (uint32_t i = 0; i < n; i++) {
        float p[3], t[3];
        memcpy(p, in + 12u * i, 12);
        transform(v, clipping, p[0], p[1], p[2], t);
        if (!is_finite_bits(bits_of(t[0])) || !is_finite_bits(bits_of(t[1])) || !is_finite_bits(bits_of(t[2]))) ordinary = 0;
        memcpy(out + 16u * i + 4, t, 12);
        if (clipping) {
            const sides_t s = sides_of(t[0], t[1], t[2], v->scale, v->near_at, v->far_at);
            wr32(out, 16u * i, code_of(&s));
        }
    }
    return ordinary;
}

#ifdef GK_X86
/* Infinity times zero is a NaN, so one compare catches both. */
static inline __m128 not_finite(__m128 x, __m128 y, __m128 z) {
    const __m128 zero = _mm_setzero_ps();
    return _mm_or_ps(_mm_cmpunord_ps(_mm_mul_ps(x, zero), _mm_mul_ps(y, zero)),
                     _mm_cmpunord_ps(_mm_mul_ps(z, zero), zero));
}

/* Four points of 12 bytes into their x, y and z. */
#define DEINTERLEAVE(in, i, X, Y, Z)                                                         \
    do {                                                                                     \
        const __m128 v0 = _mm_loadu_ps((const float*)(const void*)((in) + 12u * (i)));       \
        const __m128 v1 = _mm_loadu_ps((const float*)(const void*)((in) + 12u * (i) + 16));  \
        const __m128 v2 = _mm_loadu_ps((const float*)(const void*)((in) + 12u * (i) + 32));  \
        const __m128 t0 = _mm_shuffle_ps(v1, v2, _MM_SHUFFLE(2, 1, 3, 2));                   \
        const __m128 t1 = _mm_shuffle_ps(v0, v1, _MM_SHUFFLE(1, 0, 2, 1));                   \
        X = _mm_shuffle_ps(v0, t0, _MM_SHUFFLE(2, 0, 3, 0));                                 \
        Y = _mm_shuffle_ps(t1, t0, _MM_SHUFFLE(3, 1, 2, 0));                                 \
        Z = _mm_shuffle_ps(t1, v2, _MM_SHUFFLE(3, 0, 3, 1));                                 \
    } while (0)

#define STORE_FOUR(out, i, C, X, Y, Z)                                                  \
    do {                                                                                \
        __m128 r0 = C, r1 = X, r2 = Y, r3 = Z;                                          \
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);                                              \
        _mm_storeu_ps((float*)(void*)((out) + 16u * (i)), r0);                          \
        _mm_storeu_ps((float*)(void*)((out) + 16u * (i) + 16), r1);                     \
        _mm_storeu_ps((float*)(void*)((out) + 16u * (i) + 32), r2);                     \
        _mm_storeu_ps((float*)(void*)((out) + 16u * (i) + 48), r3);                     \
    } while (0)

#ifdef GK_AVX
__attribute__((target("avx"))) static int points_avx(const view_t* v, int clipping, const uint8_t* in, uint8_t* out,
                                                     uint32_t n) {
    __m256d m[12];
    for (int k = 0; k < 12; k++) m[k] = _mm256_set1_pd(v->m[k]);
    const __m256d scale = _mm256_set1_pd(v->scale), near_at = _mm256_set1_pd(v->near_at), far_at = _mm256_set1_pd(v->far_at);
    const __m256d near_scaled = _mm256_mul_pd(near_at, scale), far_scaled = _mm256_mul_pd(far_at, scale);
    const __m256d sign = _mm256_set1_pd(-0.0);
    __m128 unordered = _mm_setzero_ps();
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128 X, Y, Z;
        DEINTERLEAVE(in, i, X, Y, Z);
        const __m256d px = _mm256_cvtps_pd(X), py = _mm256_cvtps_pd(Y), pz = _mm256_cvtps_pd(Z);
        const __m128 tx = _mm256_cvtpd_ps(_mm256_add_pd(
            _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(px, m[0]), _mm256_mul_pd(py, m[3])), _mm256_mul_pd(m[6], pz)), m[9]));
        __m128 ty, tz;
        if (clipping) {
            ty = _mm256_cvtpd_ps(_mm256_add_pd(
                _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(px, m[1]), _mm256_mul_pd(m[7], pz)), _mm256_mul_pd(m[4], py)), m[10]));
            tz = _mm256_cvtpd_ps(_mm256_add_pd(
                _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(m[8], pz), _mm256_mul_pd(m[5], py)), _mm256_mul_pd(m[2], px)), m[11]));
        } else {
            ty = _mm256_cvtpd_ps(_mm256_add_pd(
                _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(px, m[1]), _mm256_mul_pd(m[4], py)), _mm256_mul_pd(m[7], pz)), m[10]));
            tz = _mm256_cvtpd_ps(_mm256_add_pd(
                _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(m[5], py), _mm256_mul_pd(px, m[2])), _mm256_mul_pd(m[8], pz)), m[11]));
        }
        unordered = _mm_or_ps(unordered, not_finite(tx, ty, tz));
        if (clipping) {
            const __m256d x = _mm256_cvtps_pd(tx), y = _mm256_cvtps_pd(ty), z = _mm256_cvtps_pd(tz);
            const __m256d a = _mm256_mul_pd(y, scale);
#define SIGN_OF(d) _mm_srli_epi32(_mm_castps_si128(_mm256_cvtpd_ps(d)), 31)
            const __m128i left = SIGN_OF(_mm256_sub_pd(a, _mm256_sub_pd(_mm256_xor_pd(x, sign), y)));
            const __m128i right = SIGN_OF(_mm256_sub_pd(a, _mm256_sub_pd(x, y)));
            const __m128i bottom = SIGN_OF(_mm256_sub_pd(a, _mm256_sub_pd(_mm256_xor_pd(z, sign), y)));
            const __m128i top = SIGN_OF(_mm256_sub_pd(a, _mm256_sub_pd(z, y)));
            const __m128i nearer = SIGN_OF(_mm256_sub_pd(near_scaled, _mm256_sub_pd(near_at, y)));
            const __m128i farther = SIGN_OF(_mm256_sub_pd(far_scaled, _mm256_sub_pd(y, far_at)));
#undef SIGN_OF
            __m128i code = _mm_or_si128(_mm_slli_epi32(nearer, 5), _mm_slli_epi32(farther, 4));
            code = _mm_or_si128(code, _mm_or_si128(_mm_slli_epi32(bottom, 3), _mm_slli_epi32(top, 2)));
            code = _mm_or_si128(code, _mm_or_si128(_mm_slli_epi32(right, 1), left));
            STORE_FOUR(out, i, _mm_castsi128_ps(code), tx, ty, tz);
        } else {
            float t[3][4];
            _mm_storeu_ps(t[0], tx), _mm_storeu_ps(t[1], ty), _mm_storeu_ps(t[2], tz);
            for (int k = 0; k < 4; k++) {
                const float one[3] = { t[0][k], t[1][k], t[2][k] };
                memcpy(out + 16u * (i + k) + 4, one, 12);
            }
        }
    }
    const int ordinary = !_mm_movemask_ps(unordered);
    return points_scalar(v, clipping, in + 12u * i, out + 16u * i, n - i) && ordinary;
}
#endif

static int points_sse2(const view_t* v, int clipping, const uint8_t* in, uint8_t* out, uint32_t n) {
    __m128d m[12];
    for (int k = 0; k < 12; k++) m[k] = _mm_set1_pd(v->m[k]);
    const __m128d scale = _mm_set1_pd(v->scale), near_at = _mm_set1_pd(v->near_at), far_at = _mm_set1_pd(v->far_at);
    const __m128d near_scaled = _mm_mul_pd(near_at, scale), far_scaled = _mm_mul_pd(far_at, scale);
    const __m128d sign = _mm_set1_pd(-0.0);
    __m128 unordered = _mm_setzero_ps();
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128 X, Y, Z, t[2][3];
        __m128i codes[2];
        DEINTERLEAVE(in, i, X, Y, Z);
        for (int h = 0; h < 2; h++) {
            const __m128d px = _mm_cvtps_pd(h ? _mm_movehl_ps(X, X) : X), py = _mm_cvtps_pd(h ? _mm_movehl_ps(Y, Y) : Y),
                          pz = _mm_cvtps_pd(h ? _mm_movehl_ps(Z, Z) : Z);
            t[h][0] = _mm_cvtpd_ps(_mm_add_pd(
                _mm_add_pd(_mm_add_pd(_mm_mul_pd(px, m[0]), _mm_mul_pd(py, m[3])), _mm_mul_pd(m[6], pz)), m[9]));
            if (clipping) {
                t[h][1] = _mm_cvtpd_ps(_mm_add_pd(
                    _mm_add_pd(_mm_add_pd(_mm_mul_pd(px, m[1]), _mm_mul_pd(m[7], pz)), _mm_mul_pd(m[4], py)), m[10]));
                t[h][2] = _mm_cvtpd_ps(_mm_add_pd(
                    _mm_add_pd(_mm_add_pd(_mm_mul_pd(m[8], pz), _mm_mul_pd(m[5], py)), _mm_mul_pd(m[2], px)), m[11]));
            } else {
                t[h][1] = _mm_cvtpd_ps(_mm_add_pd(
                    _mm_add_pd(_mm_add_pd(_mm_mul_pd(px, m[1]), _mm_mul_pd(m[4], py)), _mm_mul_pd(m[7], pz)), m[10]));
                t[h][2] = _mm_cvtpd_ps(_mm_add_pd(
                    _mm_add_pd(_mm_add_pd(_mm_mul_pd(m[5], py), _mm_mul_pd(px, m[2])), _mm_mul_pd(m[8], pz)), m[11]));
            }
            if (clipping) {
                const __m128d x = _mm_cvtps_pd(t[h][0]), y = _mm_cvtps_pd(t[h][1]), z = _mm_cvtps_pd(t[h][2]);
                const __m128d a = _mm_mul_pd(y, scale);
#define SIGN_OF(d) _mm_srli_epi32(_mm_castps_si128(_mm_cvtpd_ps(d)), 31)
                const __m128i left = SIGN_OF(_mm_sub_pd(a, _mm_sub_pd(_mm_xor_pd(x, sign), y)));
                const __m128i right = SIGN_OF(_mm_sub_pd(a, _mm_sub_pd(x, y)));
                const __m128i bottom = SIGN_OF(_mm_sub_pd(a, _mm_sub_pd(_mm_xor_pd(z, sign), y)));
                const __m128i top = SIGN_OF(_mm_sub_pd(a, _mm_sub_pd(z, y)));
                const __m128i nearer = SIGN_OF(_mm_sub_pd(near_scaled, _mm_sub_pd(near_at, y)));
                const __m128i farther = SIGN_OF(_mm_sub_pd(far_scaled, _mm_sub_pd(y, far_at)));
#undef SIGN_OF
                __m128i code = _mm_or_si128(_mm_slli_epi32(nearer, 5), _mm_slli_epi32(farther, 4));
                code = _mm_or_si128(code, _mm_or_si128(_mm_slli_epi32(bottom, 3), _mm_slli_epi32(top, 2)));
                codes[h] = _mm_or_si128(code, _mm_or_si128(_mm_slli_epi32(right, 1), left));
            }
        }
        const __m128 tx = _mm_movelh_ps(t[0][0], t[1][0]), ty = _mm_movelh_ps(t[0][1], t[1][1]),
                     tz = _mm_movelh_ps(t[0][2], t[1][2]);
        unordered = _mm_or_ps(unordered, not_finite(tx, ty, tz));
        if (clipping) {
            const __m128i code = _mm_unpacklo_epi64(codes[0], codes[1]);
            STORE_FOUR(out, i, _mm_castsi128_ps(code), tx, ty, tz);
        } else {
            float c[3][4];
            _mm_storeu_ps(c[0], tx), _mm_storeu_ps(c[1], ty), _mm_storeu_ps(c[2], tz);
            for (int k = 0; k < 4; k++) {
                const float one[3] = { c[0][k], c[1][k], c[2][k] };
                memcpy(out + 16u * (i + k) + 4, one, 12);
            }
        }
    }
    const int ordinary = !_mm_movemask_ps(unordered);
    return points_scalar(v, clipping, in + 12u * i, out + 16u * i, n - i) && ordinary;
}
#endif

static int points(const view_t* v, int clipping, const uint8_t* in, uint8_t* out, uint32_t n) {
#ifdef GK_X86
    switch (level()) {
#ifdef GK_AVX
    case GEOMETRY_AVX: return points_avx(v, clipping, in, out, n);
#endif
    case GEOMETRY_SSE2: return points_sse2(v, clipping, in, out, n);
    }
#else
    (void)level;
#endif
    return points_scalar(v, clipping, in, out, n);
}

static void declined_points(void) {
    s_stats.lifted++;
    mesh_points_lifted();
}

void mesh_points(void) {
    uint8_t* const m = (uint8_t*)ADDR(0);
    const uint32_t S = g_esp, self = g_ecx;
    const uint32_t frame = S - FRAME_BELOW, frame_len = FRAME_BELOW + FRAME_ABOVE;
    s_stats.calls++;
    if (S < FRAME_BELOW || (uint64_t)frame + frame_len > 0x100000000ull || overlaps(self + 0x10ull, 4, frame, frame_len)) {
        declined_points();
        return;
    }
    const uint32_t matrix = rd32(m, S + 4), camera = rd32(m, S + 8), out = rd32(m, S + 0x10);
    const int clipping = m[S + 0x14] != 0;
    const uint32_t mesh = rd32(m, self + 0x10), count = rd32(m, mesh + 0x30), in = rd32(m, mesh + 0x34);
    uint32_t clip = 0, table = 0;
    view_t v;
    memset(&v, 0, sizeof v);
    if (count > MOST_POINTS || (recomp_yield_hook && g_backedges + (uint64_t)count >= YIELD_EVERY)) {
        declined_points();
        return;
    }
    if (clipping) {
        clip = rd32(m, camera + 0xD0);
        table = rd32(m, clip);
        if (rd32(m, table + 0x78) != PERSPECTIVE_OUTCODE_VA) {
            declined_points();
            return;
        }
    }
    const struct {
        uint64_t at, bytes;
    } read[] = {
        { in, 12ull * count },     { matrix, 0x30 },           { mesh + 0x30ull, 8 },
        { self + 0x10ull, 4 },     { camera + 0xD0ull, 4 },    { clip, clipping ? 0x24 : 0 },
        { table + 0x78ull, clipping ? 4 : 0 }, { SCALE_VA, clipping ? 8 : 0 },
    };
    for (size_t k = 0; k < sizeof read / sizeof read[0]; k++) {
        if (!read[k].bytes) continue;
        if (read[k].at + read[k].bytes > 0x100000000ull || overlaps(read[k].at, read[k].bytes, frame, frame_len) ||
            overlaps(read[k].at, read[k].bytes, out, 16ull * count)) {
            declined_points();
            return;
        }
    }
    if ((uint64_t)out + 16ull * count > 0x100000000ull || overlaps(out, 16ull * count, frame, frame_len)) {
        declined_points();
        return;
    }
    if (count) {
        for (int k = 0; k < 12; k++) v.m[k] = (double)rdf(m, matrix + 4u * (uint32_t)k);
        if (clipping) {
            memcpy(&v.scale, m + SCALE_VA, 8);
            v.near_at = (double)rdf(m, clip + 0x18);
            v.far_at = (double)rdf(m, clip + 0x20);
            if (!is_finite_bits(rd32(m, clip + 0x18)) || !is_finite_bits(rd32(m, clip + 0x20))) {
                declined_points();
                return;
            }
        }
        if (!points(&v, clipping, m + in, m + out, count)) {
            declined_points();
            return;
        }
    }

    wr32(m, S - 0x18, g_ebx);
    wr32(m, S - 0x1C, g_ebp);
    wr32(m, S - 0x20, g_esi);
    wr32(m, S - 0x24, g_edi);
    wr32(m, S - 0x10, self);
    if (clipping) {
        wr32(m, S - 0x14, clip);
        wr32(m, S + 8, count);
    }
    if (count) {
        const uint32_t last = out + 16u * (count - 1);
        memcpy(m + S - 0xC, m + last + 4, 12);
        if (clipping) {
            const sides_t s = sides_of(rdf(m, last + 4), rdf(m, last + 8), rdf(m, last + 12), v.scale, v.near_at, v.far_at);
            wr32(m, S + 4, rd32(m, last));
            wr32(m, S + 0x14, out + 4u + 16u * count);
            wr32(m, S - 0x28, bits_of(s.near_side));
            wr32(m, S - 0x2C, S + 4);
            wr32(m, S - 0x30, CALL_RETURN);
            wr32(m, S - 0x34, bits_of(s.left));
            wr32(m, S - 0x38, bits_of(s.right));
            wr32(m, S - 0x3C, bits_of(s.top));
            wr32(m, S - 0x40, bits_of(s.bottom));
            wr32(m, S - 0x44, bits_of(s.far_side));
        }
    }
    g_eax = mesh;
    g_ecx = clipping ? (count ? count : clip) : (count ? matrix : 0);
    g_edx = clipping ? count : 12u * count;
    g_backedges += count;
    g_esp = S + 0x18;
    g_flag_k = FK_ADD, g_flag_a = S - 0x14, g_flag_b = 0x14, g_flag_cf = (uint32_t)(S - 0x14 + 0x14) < S - 0x14;
    g_cur_func = MESH_POINTS_VA;
    s_stats.native++;
    s_stats.points += count;
}

/* The frame of the terrain vertex loop around its esp: the outcode callee's below, the loop's own above. */
#define TERRAIN_BELOW 0x20u
#define TERRAIN_BYTES 0x88u
#define TERRAIN_READ 0x18u
#define GUEST_TOP 0xFFF00000u
/* The loop's own stack slots, fixed by the fingerprinted bytes: the last vertex's y, the list cursor, its height. */
#define SLOT_Y 0x5Cu
#define SLOT_CURSOR 0x60u
#define SLOT_HEIGHT 0x64u

static int terrain_declined(void) {
    s_stats.terrain_lifted++;
    return 0;
}

#ifdef GK_X86
static inline uint16_t rd16(const uint8_t* m, uint32_t va) {
    uint16_t v;
    memcpy(&v, m + va, 2);
    return v;
}

/* An access of up to TERRAIN_READ bytes at `at` neither wraps nor reaches the loop's frame. */
static inline int apart(uint32_t at, uint32_t frame) {
    return at < GUEST_TOP && at - (frame - TERRAIN_READ) >= TERRAIN_BYTES + TERRAIN_READ;
}

static inline int reaches(uint32_t vertex, uint32_t at, uint32_t bytes) { return vertex - at + 15u < bytes + 15u; }

/* The vertex loop of the terrain transform (sub_0049FC80, 0x0049FD3E to 0x0049FE4B): every corner of every triangle of
 * the list whose output vertex is still marked 0x40 is moved to camera space and given the perspective camera's outcode.
 * Stopping at a triangle's head and returning 0 is exact: the lifted loop resumes there and skips the vertices done. */
int lift_region_0049FD3E(void) {
    if (lift_region_terrain_transform_hook) lift_region_terrain_transform_hook();
    if (!lift_regions_enabled()) return terrain_declined();
    uint8_t* const m = (uint8_t*)ADDR(0);
    const uint32_t E = g_esp, out = g_ebx;
    if (E < TERRAIN_BELOW + TERRAIN_READ || E >= GUEST_TOP || out >= GUEST_TOP - 0x100000u) return terrain_declined();
    const uint32_t frame = E - TERRAIN_BELOW;
    const uint32_t list = rd32(m, E + 0x10), clip = rd32(m, E + 0x14);
    if (!apart(list, frame) || !apart(clip, frame) || !apart(clip + TERRAIN_READ, frame)) return terrain_declined();
    const uint32_t table = rd32(m, clip);
    if (!apart(table + 0x78u, frame) || rd32(m, table + 0x78u) != PERSPECTIVE_OUTCODE_VA) return terrain_declined();
    for (uint32_t k = 0; k < 12; k++)
        if (!is_finite_bits(rd32(m, E + 0x28 + 4 * k))) return terrain_declined();
    if (!is_finite_bits(rd32(m, clip + 0x18)) || !is_finite_bits(rd32(m, clip + 0x20))) return terrain_declined();
    double scale;
    memcpy(&scale, m + SCALE_VA, 8);
    const double near_at = (double)rdf(m, clip + 0x18), far_at = (double)rdf(m, clip + 0x20);
#define M(offset) ((double)rdf(m, E + (offset)))
    /* The addition order of each component: x and y share one, z has its own. */
    const __m128d xy_h = _mm_set_pd(M(0x44), M(0x40)), xy_y = _mm_set_pd(M(0x38), M(0x34)),
                  xy_x = _mm_set_pd(M(0x2C), M(0x28)), xy_t = _mm_set_pd(M(0x50), M(0x4C));
    const double z_x = M(0x30), z_h = M(0x48), z_y = M(0x3C), z_t = M(0x54);
#undef M
    const __m128d scales = _mm_set1_pd(scale), negate_low = _mm_set_pd(0.0, -0.0), negate_high = _mm_set_pd(-0.0, 0.0);
    const __m128d planes = _mm_set_pd(near_at * scale, far_at * scale);

    const uint32_t count = rd32(m, list + 0x10), base = rd32(m, list + 0x14), end = base + 4u * count;
    uint32_t at = g_edx, done = 0, corners = 0, slot = 0, vertices = 0, last = 0, last_y = 0, last_h = 0;
    uint32_t most = MOST_TRIANGLES;
    if (recomp_yield_hook) {
        const uint32_t left = g_backedges < YIELD_EVERY ? (YIELD_EVERY - 1u - g_backedges) / 4u : 0u;
        if (left < most) most = left;
    }
    int finished = 0;
    while (done < most && apart(at, frame)) {
        corners = rd32(m, at);
        if (!apart(corners, frame)) break;
        uint32_t k;
        for (k = 0; k < 3; k++) {
            const uint32_t v = rd32(m, corners + 4 * k);
            if (!apart(v, frame)) break;
            slot = (uint32_t)rd16(m, v + 0x10) << 4;
            const uint32_t dst = out + slot;
            if (!apart(dst, frame)) break;
            if (!(m[dst] & 0x40)) continue;
            const uint32_t height_at = rd32(m, v + 8) + 4u * (uint32_t)((int)m[v + 5] - (int)m[v + 4]);
            if (!apart(height_at, frame) || reaches(dst, clip, 0x24) || reaches(dst, list + 0x10, 8) ||
                reaches(dst, table + 0x78u, 4) || reaches(dst, SCALE_VA, 8))
                break;
            const uint32_t uy = rd16(m, v + 2), uh = rd32(m, height_at);
            const double x = (double)rd16(m, v), y = (double)uy, h = (double)(int32_t)uh;
            const __m128d xy = _mm_add_pd(
                _mm_add_pd(_mm_add_pd(_mm_mul_pd(xy_h, _mm_set1_pd(h)), _mm_mul_pd(xy_y, _mm_set1_pd(y))),
                           _mm_mul_pd(xy_x, _mm_set1_pd(x))),
                xy_t);
            const __m128 fxy = _mm_cvtpd_ps(xy);
            const float fz = (float)(((z_x * x + z_h * h) + z_y * y) + z_t);
            const __m128 p = _mm_movelh_ps(fxy, _mm_set_ss(fz));
            if (_mm_movemask_ps(_mm_cmpunord_ps(_mm_mul_ps(p, _mm_setzero_ps()), _mm_setzero_ps()))) break;
            /* A double's sign survives the float the original keeps each distance in. */
            const __m128d rounded = _mm_cvtps_pd(p);
            const __m128d px = _mm_unpacklo_pd(rounded, rounded), py = _mm_unpackhi_pd(rounded, rounded),
                          pz = _mm_set1_pd((double)fz);
            const __m128d a = _mm_mul_pd(py, scales);
            const __m128d sides = _mm_sub_pd(a, _mm_sub_pd(_mm_xor_pd(px, negate_low), py));
            const __m128d lids = _mm_sub_pd(a, _mm_sub_pd(_mm_xor_pd(pz, negate_high), py));
            const __m128d far_near = _mm_sub_pd(planes, _mm_sub_pd(_mm_move_sd(_mm_set1_pd(near_at), py),
                                                                   _mm_move_sd(py, _mm_set_sd(far_at))));
            const uint32_t code = (uint32_t)_mm_movemask_pd(sides) | (uint32_t)_mm_movemask_pd(lids) << 2 |
                                  (uint32_t)_mm_movemask_pd(far_near) << 4;
            _mm_storel_epi64((__m128i*)(void*)(m + dst + 4), _mm_castps_si128(p));
            memcpy(m + dst + 12, &fz, 4);
            wr32(m, dst, code);
            last = dst, last_y = uy, last_h = uh;
            vertices++;
        }
        if (k < 3) break;
        done++;
        at += 4;
        if (at >= end) {
            finished = 1;
            break;
        }
    }

    if (vertices) {
        const sides_t s = sides_of(rdf(m, last + 4), rdf(m, last + 8), rdf(m, last + 12), scale, near_at, far_at);
        wr32(m, E + 0x18, rd32(m, last));
        memmove(m + E + 0x1C, m + last + 4, 12);
        wr32(m, E + SLOT_Y, last_y);
        wr32(m, E + SLOT_HEIGHT, last_h);
        wr32(m, E - 0x04, bits_of(s.near_side));
        wr32(m, E - 0x08, E + 0x18);
        wr32(m, E - 0x0C, CALL_RETURN);
        wr32(m, E - 0x10, bits_of(s.left));
        wr32(m, E - 0x14, bits_of(s.right));
        wr32(m, E - 0x18, bits_of(s.top));
        wr32(m, E - 0x1C, bits_of(s.bottom));
        wr32(m, E - 0x20, bits_of(s.far_side));
        s_stats.terrain_vertices += vertices;
    }
    g_backedges += 4u * done;
    if (done) {
        g_edx = at;
        wr32(m, E + SLOT_CURSOR, at);
    }
    if (!finished) return terrain_declined();
    g_eax = base;
    g_ecx = end;
    g_edi = corners + 12;
    g_ebp = 0;
    g_esi = slot;
    g_flag_k = FK_CMP, g_flag_a = at, g_flag_b = end, g_flag_cf = 0;
    s_stats.terrain_native++;
    return 1;
}
#else
int lift_region_0049FD3E(void) {
    if (lift_region_terrain_transform_hook) lift_region_terrain_transform_hook();
    return terrain_declined();
}
#endif
