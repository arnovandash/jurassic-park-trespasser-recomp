#include "polygon_partition.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define PP_X86 1
#endif

#define MAX_POLYGONS 0x40000u
#define FIRST_CAPACITY 1024u
#define LANES 8u
#define POLYGON_SIZE 0x7Cu
#define FRAME_BELOW 0x40u
#define FRAME_ABOVE 8u
#define YIELD_EVERY 0x10000u
#define AREA_SCALE GVA(0x006474D4)
/* Measured in water_tests: the sorted prefix beats the SIMD scan only near 400 candidates against 1100 occluders with
 * spread depths, and the scalar scan from about 60 against 500. */
#define SORT_MIN_CANDIDATES 512u
#define SORT_MIN_OCCLUDERS 2048u
#define SORT_MIN_CANDIDATES_SCALAR 64u
#define SORT_MIN_OCCLUDERS_SCALAR 512u

recomp_func_t polygon_partition_lifted;
void (*polygon_partition_prepass)(uint32_t list);
void (*polygon_partition_meshes)(uint32_t list);
void (*polygon_partition_early)(int on);

typedef struct {
    int32_t *x0, *y0, *x1, *y1;
    uint32_t* zmax;
} occluders_t;

/* Scratch kept between calls; grown when a frame has more polygons. sorted holds the occluders by falling zmax. */
static struct {
    uint32_t cap;
    occluders_t occ, sorted;
    uint32_t *candidates, *hit, *hit_area, *key, *order, *key_tmp, *order_tmp;
} W;

static polygon_partition_stats_t g_stats;
static int g_strategy = POLYGON_PARTITION_AUTO;

typedef int (*scan_fn)(const occluders_t*, uint32_t, int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t*);

/* Each scanner reports whether an occluder deeper than z overlaps the rectangle, and how many it looked at. */
static int scan_scalar(const occluders_t* o, uint32_t n, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t z, uint32_t* seen) {
    for (uint32_t i = 0; i < n; i++)
        if (o->zmax[i] > z && o->x1[i] > x0 && o->x0[i] < x1 && o->y1[i] > y0 && o->y0[i] < y1) {
            *seen = i + 1;
            return 1;
        }
    *seen = n;
    return 0;
}

#ifdef PP_X86
static int scan_sse2(const occluders_t* o, uint32_t n, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t z, uint32_t* seen) {
    const __m128i bias = _mm_set1_epi32((int)0x80000000u), pz = _mm_set1_epi32((int)(z ^ 0x80000000u));
    const __m128i px0 = _mm_set1_epi32(x0), py0 = _mm_set1_epi32(y0), px1 = _mm_set1_epi32(x1), py1 = _mm_set1_epi32(y1);
    for (uint32_t i = 0; i < n; i += 4) {
        __m128i m = _mm_cmpgt_epi32(_mm_xor_si128(_mm_loadu_si128((const __m128i*)(o->zmax + i)), bias), pz);
        m = _mm_and_si128(m, _mm_cmpgt_epi32(_mm_loadu_si128((const __m128i*)(o->x1 + i)), px0));
        m = _mm_and_si128(m, _mm_cmpgt_epi32(px1, _mm_loadu_si128((const __m128i*)(o->x0 + i))));
        m = _mm_and_si128(m, _mm_cmpgt_epi32(_mm_loadu_si128((const __m128i*)(o->y1 + i)), py0));
        m = _mm_and_si128(m, _mm_cmpgt_epi32(py1, _mm_loadu_si128((const __m128i*)(o->y0 + i))));
        if (_mm_movemask_epi8(m)) {
            *seen = i + 4;
            return 1;
        }
    }
    *seen = n;
    return 0;
}

__attribute__((target("avx2"))) static int scan_avx2(const occluders_t* o, uint32_t n, int32_t x0, int32_t y0, int32_t x1,
                                                      int32_t y1, uint32_t z, uint32_t* seen) {
    const __m256i bias = _mm256_set1_epi32((int)0x80000000u), pz = _mm256_set1_epi32((int)(z ^ 0x80000000u));
    const __m256i px0 = _mm256_set1_epi32(x0), py0 = _mm256_set1_epi32(y0), px1 = _mm256_set1_epi32(x1),
                  py1 = _mm256_set1_epi32(y1);
    for (uint32_t i = 0; i < n; i += 8) {
        __m256i m = _mm256_cmpgt_epi32(_mm256_xor_si256(_mm256_loadu_si256((const __m256i*)(o->zmax + i)), bias), pz);
        m = _mm256_and_si256(m, _mm256_cmpgt_epi32(_mm256_loadu_si256((const __m256i*)(o->x1 + i)), px0));
        m = _mm256_and_si256(m, _mm256_cmpgt_epi32(px1, _mm256_loadu_si256((const __m256i*)(o->x0 + i))));
        m = _mm256_and_si256(m, _mm256_cmpgt_epi32(_mm256_loadu_si256((const __m256i*)(o->y1 + i)), py0));
        m = _mm256_and_si256(m, _mm256_cmpgt_epi32(py1, _mm256_loadu_si256((const __m256i*)(o->y0 + i))));
        if (!_mm256_testz_si256(m, m)) {
            *seen = i + 8;
            return 1;
        }
    }
    *seen = n;
    return 0;
}

static int os_has_avx2(void) {
    uint32_t a, b, c, d, lo, hi;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0u), "c"(0u));
    if (a < 7u) return 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u), "c"(0u));
    if (!(c & (1u << 27)) || !(c & (1u << 28))) return 0;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0u));
    if ((lo & 6u) != 6u) return 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7u), "c"(0u));
    return (b >> 5) & 1u;
}
#endif

static int g_level = -1;

int polygon_partition_best_level(void) {
#ifdef PP_X86
    return os_has_avx2() ? POLYGON_PARTITION_AVX2 : POLYGON_PARTITION_SSE2;
#else
    return POLYGON_PARTITION_SCALAR;
#endif
}

void polygon_partition_set_level(int level) {
    const int best = polygon_partition_best_level();
    g_level = level < 0 ? 0 : level > best ? best : level;
}

int polygon_partition_level(void) {
    if (g_level < 0) polygon_partition_set_level(POLYGON_PARTITION_AVX2);
    return g_level;
}

void polygon_partition_set_strategy(int strategy) { g_strategy = strategy; }

void polygon_partition_stats(polygon_partition_stats_t* out) { *out = g_stats; }

void polygon_partition_reset_stats(void) { memset(&g_stats, 0, sizeof g_stats); }

static scan_fn scanner(void) {
#ifdef PP_X86
    switch (polygon_partition_level()) {
    case POLYGON_PARTITION_AVX2: return scan_avx2;
    case POLYGON_PARTITION_SSE2: return scan_sse2;
    }
#else
    (void)polygon_partition_level;
#endif
    return scan_scalar;
}

static int grow_array(void** p, uint32_t count, size_t size) {
    void* q = realloc(*p, (size_t)count * size);
    if (!q) return 0;
    *p = q;
    return 1;
}

static int grow_occluders(occluders_t* o, uint32_t count) {
    return grow_array((void**)&o->x0, count, 4) && grow_array((void**)&o->y0, count, 4) && grow_array((void**)&o->x1, count, 4) &&
           grow_array((void**)&o->y1, count, 4) && grow_array((void**)&o->zmax, count, 4);
}

/* Room for n polygons and their padding to a whole SIMD block; 0 when the memory is not there (the lifted body runs). */
static int reserve(uint32_t n) {
    uint32_t cap = W.cap ? W.cap : FIRST_CAPACITY, slots;
    if (n <= W.cap) return 1;
    while (cap < n) cap *= 2;
    slots = cap + LANES;
    if (!grow_occluders(&W.occ, slots) || !grow_occluders(&W.sorted, slots) || !grow_array((void**)&W.candidates, cap, 4) ||
        !grow_array((void**)&W.hit, cap, 4) || !grow_array((void**)&W.hit_area, cap, 4) || !grow_array((void**)&W.key, slots, 4) ||
        !grow_array((void**)&W.order, slots, 4) || !grow_array((void**)&W.key_tmp, slots, 4) || !grow_array((void**)&W.order_tmp, slots, 4))
        return 0;
    W.cap = cap;
    return 1;
}

static void pad(occluders_t* o, uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to; i++) o->zmax[i] = 0, o->x0[i] = o->y0[i] = o->x1[i] = o->y1[i] = 0;
}

/* The occluders by falling zmax (an LSD radix sort of ~zmax, stable), so the ones deeper than a candidate are a prefix. */
static void sort_occluders(uint32_t n) {
    uint32_t *key = W.key, *order = W.order, *key_tmp = W.key_tmp, *order_tmp = W.order_tmp;
    for (uint32_t i = 0; i < n; i++) key[i] = ~W.occ.zmax[i], order[i] = i;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        uint32_t count[257] = { 0 };
        for (uint32_t i = 0; i < n; i++) count[((key[i] >> shift) & 0xFFu) + 1]++;
        if (count[((key[0] >> shift) & 0xFFu) + 1] == n) continue;
        for (unsigned d = 0; d < 256; d++) count[d + 1] += count[d];
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t at = count[(key[i] >> shift) & 0xFFu]++;
            key_tmp[at] = key[i], order_tmp[at] = order[i];
        }
        uint32_t* t = key;
        key = key_tmp, key_tmp = t;
        t = order, order = order_tmp, order_tmp = t;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t from = order[i];
        W.sorted.x0[i] = W.occ.x0[from], W.sorted.y0[i] = W.occ.y0[from];
        W.sorted.x1[i] = W.occ.x1[from], W.sorted.y1[i] = W.occ.y1[from];
        W.sorted.zmax[i] = W.occ.zmax[from];
    }
}

/* How many of the sorted occluders reach past z. */
static uint32_t deeper_than(uint32_t n, uint32_t z) {
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (W.sorted.zmax[mid] > z) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static inline uint32_t rd32(const uint8_t* m, uint32_t va) {
    uint32_t v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline void wr32(uint8_t* m, uint32_t va, uint32_t v) { memcpy(m + va, &v, 4); }

static inline float as_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static inline uint32_t as_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static inline int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) { return a < b + blen && b < a + alen; }

/* The projected area as the lifted body accumulates it: a double per step, stored as a float every step. Returns 0 when
 * a vertex would overlap the frame or the polygon array. */
static int polygon_area(const uint8_t* m, uint32_t p, uint32_t frame, uint32_t frame_len, uint32_t array,
                        uint32_t array_len, uint32_t* area_out, uint32_t* trips) {
    const uint32_t count = rd32(m, p), verts = rd32(m, p + 4);
    float area = 0.0f;
    *trips = 0;
    if (count > 2) {
        const uint64_t bytes = 4ull * count;
        if ((uint64_t)verts + bytes > 0x100000000ull || overlaps(verts, bytes, frame, frame_len) ||
            overlaps(verts, bytes, array, array_len))
            return 0;
        const uint32_t v0 = rd32(m, verts);
        for (uint32_t i = 2; i < count; i++) {
            const uint32_t a = rd32(m, verts + 4 * i), b = rd32(m, verts + 4 * (i - 1));
            if (overlaps(a + 0xCull, 8, frame, frame_len) || overlaps(b + 0xCull, 8, frame, frame_len) ||
                overlaps(a + 0xCull, 8, array, array_len) || overlaps(b + 0xCull, 8, array, array_len) ||
                overlaps(v0 + 0xCull, 8, frame, frame_len) || overlaps(v0 + 0xCull, 8, array, array_len))
                return 0;
            const double ax = (double)as_float(rd32(m, b + 0xC)) - (double)as_float(rd32(m, a + 0xC));
            const double ay = (double)as_float(rd32(m, v0 + 0x10)) - (double)as_float(rd32(m, a + 0x10));
            const double bx = (double)as_float(rd32(m, v0 + 0xC)) - (double)as_float(rd32(m, a + 0xC));
            const double by = (double)as_float(rd32(m, b + 0x10)) - (double)as_float(rd32(m, a + 0x10));
            double cross = ax * ay - bx * by;
            if (cross < 0) cross = -cross;
            area = (float)(cross + (double)area);
        }
        *trips = count - 2;
    }
    area = (float)((double)area * (double)as_float(rd32(m, AREA_SCALE)));
    *area_out = as_bits(area);
    return 1;
}

static void fall_back(int why) {
    g_stats.fallbacks[why]++;
    polygon_partition_lifted();
}

static int sorted_pass(uint32_t candidates, uint32_t occluders) {
    if (g_strategy != POLYGON_PARTITION_AUTO) return g_strategy == POLYGON_PARTITION_SORTED;
    if (polygon_partition_level() == POLYGON_PARTITION_SCALAR)
        return candidates >= SORT_MIN_CANDIDATES_SCALAR && occluders >= SORT_MIN_OCCLUDERS_SCALAR;
    return candidates >= SORT_MIN_CANDIDATES && occluders >= SORT_MIN_OCCLUDERS;
}

void polygon_partition(void) {
    uint8_t* const m = (uint8_t*)ADDR(0);
    const uint32_t S = g_esp, object = rd32(m, S + 4);
    const uint32_t n = rd32(m, object), base = rd32(m, object + 4);
    const uint32_t frame_len = FRAME_BELOW + 8u * n + FRAME_ABOVE, frame = S - FRAME_BELOW - 8u * n;
    const uint32_t array_len = POLYGON_SIZE * n;
    const int hooked = recomp_yield_hook != NULL;
    uint32_t candidates = 0, occluders = 0, hits = 0, trips = 0;

    g_stats.calls++;
    if (g_alias_entry || !polygon_partition_lifted) {
        fall_back(POLYGON_PARTITION_FALLBACK_ALIAS);
        return;
    }
    if (polygon_partition_early) polygon_partition_early(1);
    if (polygon_partition_meshes) polygon_partition_meshes(object);
    if (polygon_partition_prepass) polygon_partition_prepass(object);
    if (polygon_partition_early) polygon_partition_early(0);
    if (n > MAX_POLYGONS || !reserve(n)) {
        fall_back(POLYGON_PARTITION_FALLBACK_CAPACITY);
        return;
    }
    if (S < FRAME_BELOW + 8u * n || (uint64_t)base + array_len > 0x100000000ull || overlaps(base, array_len, frame, frame_len) ||
        overlaps(object, 8, frame, frame_len) || overlaps(object, 8, base, array_len)) {
        fall_back(POLYGON_PARTITION_FALLBACK_LAYOUT);
        return;
    }
    if (hooked && g_backedges >= YIELD_EVERY) {
        fall_back(POLYGON_PARTITION_FALLBACK_YIELD);
        return;
    }
    g_cur_func = POLYGON_PARTITION_VA;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = base + i * POLYGON_SIZE;
        if (!m[p + 0x71]) continue;
        if (m[p + 0x73]) W.candidates[candidates++] = p;
        else if (!rd32(m, p + 0x74)) {
            W.occ.x0[occluders] = (int32_t)rd32(m, p + 0x4C), W.occ.y0[occluders] = (int32_t)rd32(m, p + 0x50);
            W.occ.x1[occluders] = (int32_t)rd32(m, p + 0x54), W.occ.y1[occluders] = (int32_t)rd32(m, p + 0x58);
            W.occ.zmax[occluders++] = rd32(m, p + 0x60);
        }
    }
    if (hooked && (uint64_t)g_backedges + n + 4ull * candidates * (occluders + 1) >= YIELD_EVERY && candidates && occluders) {
        fall_back(POLYGON_PARTITION_FALLBACK_YIELD);
        return;
    }
    if (candidates && occluders) {
        const scan_fn scan = scanner();
        const uint32_t padded = (occluders + LANES - 1u) & ~(LANES - 1u);
        const int sorted = sorted_pass(candidates, occluders);
        const occluders_t* o = sorted ? &W.sorted : &W.occ;
        pad(&W.occ, occluders, padded);
        if (sorted) {
            sort_occluders(occluders);
            pad(&W.sorted, occluders, padded);
            g_stats.sorted_calls++;
        }
        for (uint32_t c = 0; c < candidates; c++) {
            const uint32_t p = W.candidates[c], z = rd32(m, p + 0x5C);
            const uint32_t reach = sorted ? (deeper_than(occluders, z) + LANES - 1u) & ~(LANES - 1u) : padded;
            uint32_t seen = 0, area, t;
            const int hit = reach && scan(o, reach, (int32_t)rd32(m, p + 0x4C), (int32_t)rd32(m, p + 0x50), (int32_t)rd32(m, p + 0x54),
                                         (int32_t)rd32(m, p + 0x58), z, &seen);
            g_stats.compares += seen;
            if (!hit) continue;
            if (!polygon_area(m, p, frame, frame_len, base, array_len, &area, &t)) {
                fall_back(POLYGON_PARTITION_FALLBACK_AREA);
                return;
            }
            W.hit[hits] = p, W.hit_area[hits++] = area;
            trips += t;
        }
    }
    for (uint32_t i = 0; i < candidates; i++) m[W.candidates[i] + 0x71] = 0;
    for (uint32_t i = 0; i < hits; i++) {
        m[W.hit[i] + 0x71] = 1;
        wr32(m, W.hit[i] + 0x34, W.hit_area[i]);
    }
    if (candidates && occluders) wr32(m, S + 4, S - FRAME_BELOW - 4u * n + 4u * candidates);
    g_backedges += n + (candidates && occluders ? candidates + trips : 0);
    g_esp = S + 4;
    g_stats.native++;
    g_stats.polygons += n;
    g_stats.candidates += candidates;
    g_stats.occluders += occluders;
    g_stats.hits += hits;
    if (n > g_stats.largest) g_stats.largest = n;
}
