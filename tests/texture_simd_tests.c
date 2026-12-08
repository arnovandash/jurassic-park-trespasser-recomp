/* The vectorised mip downsample against the per-texel reference, byte for byte, for every alpha kind. Headless. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "d3d_translate.h"
#include "resource_workers.h"

static unsigned long g_checks, g_failures;
#define CHECK(c)                                          \
    do {                                                  \
        g_checks++;                                       \
        if (!(c)) {                                       \
            g_failures++;                                 \
            printf("FAILED line %d: %s\n", __LINE__, #c); \
        }                                                 \
    } while (0)

static uint32_t s_seed = 20241206u;

static uint32_t next_random(void) {
    s_seed = s_seed * 1664525u + 1013904223u;
    return s_seed >> 8 ^ s_seed << 16;
}

static uint32_t g_src[256 * 256], g_ref[256 * 256 / 3 + 64], g_fast[256 * 256 / 3 + 64];

static void fill(unsigned long texels, unsigned kind, unsigned opaque_in_four) {
    for (unsigned long i = 0; i < texels; i++) {
        uint32_t c = next_random() & 0xFFFFFFu, alpha;
        if (kind == 0) alpha = 255u;
        else if (kind == 1) alpha = (next_random() % opaque_in_four) ? 255u : (next_random() & 1u ? 0u : 127u);
        else alpha = next_random() & 0xFFu;
        g_src[i] = (alpha << 24) | c;
    }
}

static void test_mip_kinds(void) {
    static const unsigned sizes[][2] = { { 256, 256 }, { 128, 128 }, { 64, 64 }, { 32, 32 }, { 16, 16 }, { 8, 8 }, { 4, 4 },
                                         { 256, 128 }, { 128, 256 }, { 64, 128 }, { 32, 8 }, { 8, 16 }, { 1, 1 }, { 1, 8 },
                                         { 8, 1 }, { 2, 2 }, { 3, 5 }, { 5, 3 }, { 7, 9 }, { 12, 6 }, { 17, 4 }, { 20, 20 } };
    unsigned bad = 0, binary_seen = 0;
    for (unsigned k = 0; k < 6000; k++) {
        unsigned s = k % (sizeof sizes / sizeof sizes[0]), w = sizes[s][0], h = sizes[s][1];
        unsigned dw = w > 1 ? w / 2 : 1, dh = h > 1 ? h / 2 : 1, kind = k / 22 % 3;
        unsigned long texels = (unsigned long)w * h;
        fill(texels, kind, 2u + k % 15u);
        if (kind == 1 && k % 7 == 0) g_src[next_random() % texels] = 0x00123456u;
        for (unsigned alpha_kind = 0; alpha_kind < 4; alpha_kind++) {
            int forced = (int)alpha_kind;
            if (forced != D3DT_ALPHA_OPAQUE && forced != D3DT_ALPHA_BINARY && forced != D3DT_ALPHA_BLENDED) continue;
            memset(g_ref, 0x5A, sizeof g_ref);
            memset(g_fast, 0x5A, sizeof g_fast);
            d3dt_mip_downsample_reference(g_src, w, h, forced, g_ref);
            d3dt_mip_downsample(g_src, w, h, forced, g_fast);
            bad |= memcmp(g_ref, g_fast, ((size_t)dw * dh + 8) * 4) != 0;
            binary_seen += forced == D3DT_ALPHA_BINARY;
        }
    }
    CHECK(binary_seen > 1000);
    CHECK(bad == 0);
}

static void test_binary_edges(void) {
    for (unsigned w = 2; w <= 70; w += 2)
        for (unsigned h = 2; h <= 6; h += 2) {
            unsigned dw = w / 2, dh = h / 2;
            for (unsigned pattern = 0; pattern < 4; pattern++) {
                for (unsigned i = 0; i < w * h; i++) g_src[i] = 0xFF000000u | (next_random() & 0xFFFFFFu);
                if (pattern == 1) g_src[w * h - 1] &= 0x00FFFFFFu;
                if (pattern == 2) g_src[0] &= 0x00FFFFFFu;
                if (pattern == 3)
                    for (unsigned i = 0; i < w * h; i += 3) g_src[i] &= 0x00FFFFFFu;
                d3dt_mip_downsample_reference(g_src, w, h, D3DT_ALPHA_BINARY, g_ref);
                d3dt_mip_downsample(g_src, w, h, D3DT_ALPHA_BINARY, g_fast);
                CHECK(memcmp(g_ref, g_fast, (size_t)dw * dh * 4) == 0);
            }
        }
}

/* Bands in reverse order, as a pool might finish them: a band that reads or writes outside its rows shows up here. */
static unsigned g_reverse_bands;
static void reverse_split(unsigned rows, size_t texels_per_row, d3dt_rows_fn fn, void* ctx) {
    unsigned n = g_reverse_bands < rows ? g_reverse_bands : rows;
    (void)texels_per_row;
    if (!n) n = 1;
    for (unsigned i = n; i-- > 0;) fn(ctx, i, (unsigned)((unsigned long long)rows * i / n), (unsigned)((unsigned long long)rows * (i + 1u) / n));
}

static uint32_t g_chain_ref[512 * 512 * 4 / 3 + 64], g_chain_split[512 * 512 * 4 / 3 + 64];

static void test_split_mips(void) {
    static const unsigned sizes[][2] = { { 512, 512 }, { 256, 256 }, { 256, 64 }, { 64, 256 }, { 128, 128 }, { 32, 32 }, { 8, 2 }, { 1, 16 } };
    unsigned bad = 0, pool_bad = 0, runs = 0;
    rw_split_stats_t st;
    for (unsigned k = 0; k < 48; k++) {
        const unsigned w = sizes[k % 8][0], h = sizes[k % 8][1], levels = d3dt_mip_count(w, h), kind = k / 8 % 3;
        const size_t chain = d3dt_mip_chain_texels(w, h, levels);
        for (size_t i = 0; i < (size_t)w * h; i++) {
            const uint32_t c = next_random() & 0xFFFFFFu;
            const uint32_t a = kind == 0 ? 255u : kind == 1 ? (next_random() % 5u ? 255u : 0u) : next_random() & 0xFFu;
            g_chain_ref[i] = a << 24 | c;
        }
        memcpy(g_chain_split, g_chain_ref, (size_t)w * h * 4u);
        d3dt_build_mips(g_chain_ref, w, h, levels, (int)kind);
        g_reverse_bands = 1u + k % 8u;
        d3dt_build_mips_split(g_chain_split, w, h, levels, (int)kind, reverse_split);
        bad |= memcmp(g_chain_ref, g_chain_split, chain * 4u) != 0;
        memcpy(g_chain_split, g_chain_ref, (size_t)w * h * 4u);
        d3dt_build_mips_split(g_chain_split, w, h, levels, (int)kind, rw_split_rows);
        pool_bad |= memcmp(g_chain_ref, g_chain_split, chain * 4u) != 0;
        runs++;
    }
    rw_take_split_stats(&st);
    CHECK(runs == 48 && bad == 0);
    CHECK(pool_bad == 0);
    CHECK(rw_pool() == NULL || st.split_calls > 0);
    CHECK(rw_split_bands(256, 256, 3) == 4 && rw_split_bands(64, 64, 3) == 1 && rw_split_bands(128, 512, 7) == 4 &&
          rw_split_bands(2, 100000, 3) == 2 && rw_split_bands(4096, 1024, 0) == 1);
}

static double now_us(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

typedef struct {
    const uint16_t* src;
    uint32_t* dst;
    unsigned w;
} convert_job_t;

static void convert_band(void* ctx, unsigned band, unsigned first, unsigned end) {
    const convert_job_t* j = (const convert_job_t*)ctx;
    (void)band;
    for (unsigned y = first; y < end; y++) d3dt_convert_row(D3DT_FMT_RGB565, j->src + (size_t)y * j->w, j->dst + (size_t)y * j->w, j->w, 1, 0, 0);
}

static uint16_t g_565[512 * 512];

/* What a texture upload costs the guest thread: RGB565 to BGRA, then the opaque mip chain; minimum of several runs. */
static void bench_upload(unsigned side, int alpha_kind) {
    const unsigned levels = d3dt_mip_count(side, side);
    double best[2] = { 1e30, 1e30 };
    convert_job_t job = { g_565, g_chain_split, side };
    for (size_t i = 0; i < (size_t)side * side; i++) g_565[i] = (uint16_t)next_random();
    for (size_t i = 0; alpha_kind == D3DT_ALPHA_BINARY && i < (size_t)side * side; i += 5) g_565[i] = 0;
    for (int run = 0; run < 12; run++)
        for (int split = 0; split < 2; split++) {
            const double t0 = now_us();
            if (split) rw_split_rows(side, side, convert_band, &job);
            else convert_band(&job, 0, 0, side);
            d3dt_build_mips_split(g_chain_split, side, side, levels, alpha_kind, split ? rw_split_rows : NULL);
            if (now_us() - t0 < best[split]) best[split] = now_us() - t0;
        }
    printf("texture_simd_tests: %ux%u %s upload preparation %.1f us on one thread, %.1f us in bands on %u workers and this thread\n",
           side, side, alpha_kind == D3DT_ALPHA_BINARY ? "colour-keyed" : "opaque", best[0], best[1], rw_threads());
}

int main(void) {
    test_mip_kinds();
    test_binary_edges();
    test_split_mips();
    if (rw_start(3)) {
        test_split_mips();
        for (int kind = D3DT_ALPHA_OPAQUE; kind <= D3DT_ALPHA_BINARY; kind++) {
            bench_upload(128, kind);
            bench_upload(256, kind);
            bench_upload(512, kind);
        }
        rw_stop();
    }
    printf("texture_simd_tests: %lu checks, %lu failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
