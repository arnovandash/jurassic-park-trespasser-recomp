/* Differential cases and benchmarks of src/host/geometry_kernels.c, included by water_tests.c. */

#if defined(__x86_64__) || defined(__i386__) || defined(_M_IX86) || defined(_M_X64)
#define GEOMETRY_CASES_X86 1
#include <immintrin.h>
#else
#define GEOMETRY_CASES_X86 0
#endif

#define GEOMETRY_SCALE 0x00647A30u

enum { POINTS_PLAIN, POINTS_OVER_INPUT, POINTS_OVER_MATRIX, POINTS_YIELD_EDGE };

typedef struct {
    uint32_t self, matrix, camera, out, points, count, clipping;
} points_call_t;

static points_call_t g_points;

static void points_setup(uint32_t count, int extremes, int variant) {
    static const double scale = 0.0001;
    uint32_t mesh, clip, table;
    memset(G(ARENA), 0xA5, 0x4000);
    g_arena = ARENA;
    memcpy(G(GEOMETRY_SCALE), &scale, 8);
    g_points.count = count;
    g_points.self = alloc(0x20);
    mesh = alloc(0x40);
    g_points.camera = alloc(0xE0);
    clip = alloc(0x30);
    table = alloc(0x80);
    g_points.matrix = alloc(0x30);
    g_points.points = alloc(12 * count + 16);
    g_points.out = alloc(16 * count + 16);
    put32(g_points.self + 0x10, mesh);
    put32(mesh + 0x30, count);
    put32(mesh + 0x34, g_points.points);
    put32(g_points.camera + 0xD0, clip);
    put32(clip, table);
    put32(table + 0x78, 0x00633720u);
    putf(clip + 0x18, rnd_float(0.05f, 5.0f, extremes));
    putf(clip + 0x20, rnd_float(20.0f, 900.0f, extremes));
    for (int i = 0; i < 12; i++) putf(g_points.matrix + 4 * i, rnd_float(i < 9 ? -2.0f : -50.0f, i < 9 ? 2.0f : 50.0f, extremes));
    for (uint32_t i = 0; i < 3 * count; i++) putf(g_points.points + 4 * i, rnd_float(-60.0f, 60.0f, extremes));
    g_points.clipping = rnd_below(4) != 0;
    if (variant == POINTS_OVER_INPUT && count) g_points.out = g_points.points + 4 * rnd_below(2 * count);
    if (variant == POINTS_OVER_MATRIX) g_points.out = g_points.matrix + 4 * rnd_below(4);
}

static void points_arguments(void) {
    g_esp = STACK_TOP, g_ecx = g_points.self;
    put32(STACK_TOP, 0xDEAD0000u);
    put32(STACK_TOP + 4, g_points.matrix);
    put32(STACK_TOP + 8, g_points.camera);
    put32(STACK_TOP + 12, 0x1234567u);
    put32(STACK_TOP + 16, g_points.out);
    put32(STACK_TOP + 20, g_points.clipping);
}

static void points_case(unsigned long n, int extremes, int variant, int hook) {
    start_t s;
    const uint32_t count = rnd_below(8) == 0 ? rnd_below(300) : rnd_below(24);
    g_non_finite = extremes == NON_FINITE;
    points_setup(count, extremes, variant);
    g_esp = STACK_TOP;
    points_arguments();
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    if (variant == POINTS_YIELD_EDGE) s.hook = 1, s.backedges = 0x10000u - 1 - rnd_below(24);
    s.regs[1] = g_points.self;
    s.cw = k_control_words[rnd_below(4)];
    geometry_kernels_set_level((int)(n % 3));
    g_export_kind = 18;
    compare("mesh_points", n, lifted_sub_0048F760, lifted_alt_sub_0048F760, mesh_points, &s);
    g_export_kind = -1;
}

static int geometry_cases(unsigned long per_kind) {
    geometry_stats_t st;
    mesh_points_lifted = lifted_sub_0048F760;
    geometry_kernels_reset_stats();
    for (unsigned long n = 0; n < per_kind; n++) points_case(n, ORDINARY, POINTS_PLAIN, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind / 2; n++) points_case(n, FINITE_EXTREMES, POINTS_PLAIN, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind / 2; n++) points_case(n, NON_FINITE, POINTS_PLAIN, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) points_case(n, ORDINARY, POINTS_OVER_INPUT, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) points_case(n, ORDINARY, POINTS_OVER_MATRIX, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) points_case(n, ORDINARY, POINTS_YIELD_EDGE, 1);
    geometry_kernels_set_level(GEOMETRY_AVX);
    geometry_kernels_stats(&st);
    printf("geometry cases: mesh points %llu native, %llu lifted (best level %d)\n", st.native, st.lifted,
           geometry_kernels_best_level());
    return st.native && st.lifted;
}

static double geometry_median(double* ns) {
    qsort(ns, BENCH_RUNS, sizeof ns[0], ascending);
    return ns[BENCH_RUNS / 2];
}

/* The part of the transform a cache of converted meshes would avoid: points split into x, y, z and widened. It runs here
 * with nothing to overlap, so it bounds the saving from above. */
#if GEOMETRY_CASES_X86
__attribute__((target("avx"))) static double load_alone(const uint8_t* in, uint32_t n) {
    __m256d keep = _mm256_setzero_pd();
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        const __m128 v0 = _mm_loadu_ps((const float*)(const void*)(in + 12u * i));
        const __m128 v1 = _mm_loadu_ps((const float*)(const void*)(in + 12u * i + 16));
        const __m128 v2 = _mm_loadu_ps((const float*)(const void*)(in + 12u * i + 32));
        const __m128 t0 = _mm_shuffle_ps(v1, v2, _MM_SHUFFLE(2, 1, 3, 2));
        const __m128 t1 = _mm_shuffle_ps(v0, v1, _MM_SHUFFLE(1, 0, 2, 1));
        const __m256d x = _mm256_cvtps_pd(_mm_shuffle_ps(v0, t0, _MM_SHUFFLE(2, 0, 3, 0)));
        const __m256d y = _mm256_cvtps_pd(_mm_shuffle_ps(t1, t0, _MM_SHUFFLE(3, 1, 2, 0)));
        const __m256d z = _mm256_cvtps_pd(_mm_shuffle_ps(t1, v2, _MM_SHUFFLE(3, 0, 3, 1)));
        keep = _mm256_xor_pd(keep, _mm256_xor_pd(x, _mm256_xor_pd(y, z)));
    }
    return _mm256_cvtsd_f64(keep);
}
#endif

static void points_load_benchmark(uint32_t count) {
    static volatile double sink;
    double ns[BENCH_RUNS];
    const int calls = 4000;
#if !GEOMETRY_CASES_X86
    (void)sink, (void)ns, (void)calls, (void)count;
    return;
#else
    if (geometry_kernels_best_level() != GEOMETRY_AVX) return;
    for (int run = 0; run < BENCH_RUNS; run++) {
        const double t0 = seconds();
        for (int i = 0; i < calls; i++) sink = load_alone((const uint8_t*)G(g_points.points), count);
        ns[run] = (seconds() - t0) * 1e9 / calls;
    }
    (void)sink;
    printf(" (AVX load and convert alone %.0f)", geometry_median(ns));
#endif
}

static void points_benchmark(void) {
    /* 40: the game's average points per call. */
    static const uint32_t counts[] = { 8, 24, 40, 64, 256 };
    static const char* const names[] = { "lifted", "scalar", "SSE2", "AVX" };
    mesh_points_lifted = lifted_sub_0048F760;
    for (int clipping = 1; clipping >= 0; clipping--)
        for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
            start_t s;
            points_setup(counts[c], ORDINARY, POINTS_PLAIN);
            g_points.clipping = (uint32_t)clipping;
            g_esp = STACK_TOP;
            points_arguments();
            memcpy(g_initial, G(REGION_LO), sizeof g_initial);
            random_start(&s, 0);
            s.cw = 0x027F;
            printf("benchmark: mesh points %s, %3u points, ns per call (median of %d):", clipping ? "clipped" : "plain  ",
                   counts[c], BENCH_RUNS);
            for (int which = 0; which <= 1 + geometry_kernels_best_level(); which++) {
                double ns[BENCH_RUNS];
                const int calls = 4000;
                if (which) geometry_kernels_set_level(which - 1);
                for (int run = 0; run < BENCH_RUNS; run++) {
                    double t0;
                    enter(&s);
                    t0 = seconds();
                    for (int i = 0; i < calls; i++) {
                        points_arguments();
                        g_backedges = 0;
                        if (which) mesh_points();
                        else lifted_sub_0048F760();
                    }
                    ns[run] = (seconds() - t0) * 1e9 / calls;
                }
                printf(" %s %.0f", names[which], geometry_median(ns));
            }
            points_load_benchmark(counts[c]);
            printf("\n");
        }
    geometry_kernels_set_level(GEOMETRY_AVX);
}

/* The terrain vertex loop (lift_region_0049FD3E) against the lifted stretch of sub_0049FC80. */
#define TERRAIN_FRAME (STACK_TOP - 0x100u)
#define TERRAIN_OTHER_OUTCODE 0x00633721u

void lifted_region_0049FD3E(void);
void lifted_alt_region_0049FD3E(void);

enum { TERRAIN_PLAIN, TERRAIN_HEIGHTS_IN_OUT, TERRAIN_CLIP_IN_OUT, TERRAIN_OUT_AT_FRAME, TERRAIN_OTHER_CAMERA,
       TERRAIN_YIELD_EDGE };

typedef struct {
    uint32_t list, base, triangles, vertices, out, first;
} terrain_t;

static terrain_t g_terrain;

static void put16(uint32_t va, uint32_t v) {
    const uint16_t h = (uint16_t)v;
    memcpy(G(va), &h, 2);
}

/* A side*side grid of shared vertices, two triangles a cell; `marked` in 256 of the output vertices still to do. */
static void terrain_setup(uint32_t side, int extremes, int variant, uint32_t marked) {
    static const double scale = 0.0001;
    const uint32_t vertices = variant == TERRAIN_OUT_AT_FRAME ? 3 : side * side;
    const uint32_t triangles = 2 * (side - 1) * (side - 1);
    uint32_t pointers, corners, records, heights, out, clip, table;
    memset(G(ARENA), 0xA5, 0x10000);
    memcpy(G(GEOMETRY_SCALE), &scale, 8);
    g_arena = ARENA;
    g_terrain.list = alloc(0x20);
    g_terrain.base = pointers = alloc(4 * triangles + 16);
    corners = alloc(12 * triangles + 16);
    records = alloc(0x14 * (side * side) + 16);
    heights = alloc(4 * 256) + 4 * 64;
    table = alloc(0x80);
    clip = alloc(0x30);
    out = alloc(16 * vertices + 32);
    if (variant == TERRAIN_CLIP_IN_OUT) clip = out - 0x18u;
    if (variant == TERRAIN_OUT_AT_FRAME) out = TERRAIN_FRAME - 0x30u;
    if (variant == TERRAIN_HEIGHTS_IN_OUT) heights = out + 4 * rnd_below(4 * vertices);
    for (int i = -64; i < 64; i++) put32(heights + 4 * i, (uint32_t)((int)rnd_below(4000) - 2000));
    for (uint32_t i = 0; i < side * side; i++) {
        const uint32_t r = records + 0x14 * i;
        put16(r, 8 * (i % side) + rnd_below(8));
        put16(r + 2, 8 * (i / side) + rnd_below(8));
        *(uint8_t*)G(r + 4) = (uint8_t)rnd_below(64);
        *(uint8_t*)G(r + 5) = (uint8_t)rnd_below(64);
        put32(r + 8, heights);
        put16(r + 0x10, i % vertices);
    }
    for (uint32_t t = 0; t < triangles; t++) {
        const uint32_t cell = t / 2, at = cell / (side - 1) * side + cell % (side - 1);
        const uint32_t corner[3] = { at + (t & 1), at + side + (t & 1), t & 1 ? at + side : at + 1 };
        put32(pointers + 4 * t, corners + 12 * t);
        for (int k = 0; k < 3; k++) put32(corners + 12 * t + 4 * k, records + 0x14 * corner[k]);
    }
    for (uint32_t i = 0; i < vertices; i++) {
        for (uint32_t f = 4; f < 16; f += 4) put32(out + 16 * i + f, rnd());
        put32(out + 16 * i, rnd_below(256) < marked ? 0x40u : rnd_below(0x40));
    }
    put32(g_terrain.list + 0x10, triangles);
    put32(g_terrain.list + 0x14, pointers);
    put32(clip, table);
    put32(table + 0x78, variant == TERRAIN_OTHER_CAMERA ? TERRAIN_OTHER_OUTCODE : 0x00633720u);
    putf(clip + 0x18, rnd_float(0.05f, 5.0f, extremes));
    putf(clip + 0x20, rnd_float(200.0f, 9000.0f, extremes));
    if (variant == TERRAIN_CLIP_IN_OUT) put32(out, 0x40u);
    put32(TERRAIN_FRAME + 0x10, g_terrain.list);
    put32(TERRAIN_FRAME + 0x14, clip);
    for (int i = 0; i < 12; i++)
        putf(TERRAIN_FRAME + 0x28 + 4 * i, rnd_float(i < 9 ? -2.0f : -500.0f, i < 9 ? 2.0f : 500.0f, extremes));
    g_terrain.triangles = triangles, g_terrain.vertices = vertices, g_terrain.out = out;
    g_terrain.first = pointers + 4 * rnd_below(triangles);
    put32(TERRAIN_FRAME + 0x60, g_terrain.first);
}

static void native_region_0049FD3E(void) {
    if (!lift_region_0049FD3E()) lifted_region_0049FD3E();
}

static void terrain_case(unsigned long n, int variant, int extremes, int hook) {
    start_t s;
    const uint32_t side = rnd_below(8) == 0 ? 9 + rnd_below(8) : 2 + rnd_below(5);
    g_non_finite = extremes == NON_FINITE;
    for (uint32_t i = 0; i < 0x100; i += 4) put32(TERRAIN_FRAME - 0x60u + i, rnd());
    terrain_setup(side, extremes, variant, variant == TERRAIN_PLAIN && n % 5 == 0 ? 64 : 230);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[2] = g_terrain.first, s.regs[3] = g_terrain.out, s.regs[4] = TERRAIN_FRAME;
    if (variant == TERRAIN_YIELD_EDGE) s.hook = 1, s.backedges = 0x10000u - 1 - rnd_below(4 * g_terrain.triangles + 8);
    s.cw = k_control_words[rnd_below(4)];
    g_export_kind = 19;
    compare("lift_region_terrain_vertices", n, lifted_region_0049FD3E, lifted_alt_region_0049FD3E, native_region_0049FD3E,
            &s);
    g_export_kind = -1;
}

static int terrain_cases(unsigned long per_kind) {
    geometry_stats_t st, other;
    lift_regions_set_enabled(1);
    geometry_kernels_reset_stats();
    for (unsigned long n = 0; n < per_kind; n++) terrain_case(n, TERRAIN_PLAIN, ORDINARY, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind / 2; n++) terrain_case(n, TERRAIN_PLAIN, FINITE_EXTREMES, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind / 2; n++) terrain_case(n, TERRAIN_PLAIN, NON_FINITE, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) terrain_case(n, TERRAIN_HEIGHTS_IN_OUT, ORDINARY, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) terrain_case(n, TERRAIN_CLIP_IN_OUT, ORDINARY, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) terrain_case(n, TERRAIN_OUT_AT_FRAME, ORDINARY, 0);
    for (unsigned long n = 0; n < per_kind / 4; n++) terrain_case(n, TERRAIN_YIELD_EDGE, ORDINARY, 1);
    geometry_kernels_stats(&st);
    for (unsigned long n = 0; n < 40; n++) terrain_case(n, TERRAIN_OTHER_CAMERA, ORDINARY, 0);
    lift_regions_set_enabled(0);
    for (unsigned long n = 0; n < 40; n++) terrain_case(n, TERRAIN_PLAIN, ORDINARY, 0);
    lift_regions_set_enabled(1);
    geometry_kernels_stats(&other);
    printf("terrain vertex cases: %llu native, %llu returned to the lifted loop, %llu vertices\n", st.terrain_native,
           st.terrain_lifted, st.terrain_vertices);
#if GEOMETRY_CASES_X86
    return st.terrain_native && st.terrain_lifted && other.terrain_native == st.terrain_native;
#else
    /* The native terrain loop is x86 only (src/host/geometry_kernels.c): elsewhere every call returns to the lifted loop. */
    return !st.terrain_native && st.terrain_lifted && !other.terrain_native;
#endif
}

static uint32_t g_terrain_marked;

static void prepare_terrain(void) {
    for (uint32_t i = 0; i < g_terrain.vertices; i++)
        put32(g_terrain.out + 16 * i, i % 4 < g_terrain_marked ? 0x40u : 0);
    put32(TERRAIN_FRAME + 0x60, g_terrain.base);
    g_edx = g_terrain.base, g_ebx = g_terrain.out, g_esp = TERRAIN_FRAME;
}

static int terrain_nothing(void) { return 1; }

static void nothing_lifted(void) {}

static void terrain_benchmark(void) {
    static const uint32_t sides[] = { 3, 5, 9, 17 };
    for (int marked = 4; marked >= 0; marked -= 2) {
        printf("benchmark: terrain vertices, %d of 4 to transform, ns per list, lifted / host:", marked);
        for (size_t c = 0; c < sizeof sides / sizeof sides[0]; c++) {
            start_t s;
            g_non_finite = 0;
            terrain_setup(sides[c], ORDINARY, TERRAIN_PLAIN, 256);
            g_terrain_marked = (uint32_t)marked;
            memcpy(g_initial, G(REGION_LO), sizeof g_initial);
            random_start(&s, 0);
            s.regs[4] = TERRAIN_FRAME, s.cw = 0x027F, s.backedges = 0;
            printf(" | %u triangles:", g_terrain.triangles);
            bench_region(&s, prepare_terrain, lifted_region_0049FD3E, lift_region_0049FD3E);
            printf(" (restoring the marks alone:");
            bench_region(&s, prepare_terrain, nothing_lifted, terrain_nothing);
            printf(")");
        }
        printf("\n");
    }
}
