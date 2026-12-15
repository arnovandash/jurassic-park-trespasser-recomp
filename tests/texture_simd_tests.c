/* The vectorised mip downsample against the per-texel reference, byte for byte, for every alpha kind. Headless. */
#include <stdio.h>
#include <stdlib.h>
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

typedef struct {
    unsigned long visible, contaminated;
} fringe_t;

static unsigned channel_of(uint32_t t, unsigned shift) { return (t >> shift) & 0xFFu; }

/* Bilinear samples of one level, tiled, at the texel centres and the quarter points between them, as the GPU filters without
 * premultiplying. A sample that passes the 0.5 alpha test is contaminated when a channel leaves the range of the opaque
 * texels around it, which is where a key colour shows. */
static void measure_level(const uint32_t* t, unsigned w, unsigned h, fringe_t* out) {
    static const unsigned frac[5][2] = { { 1, 1 }, { 3, 1 }, { 1, 3 }, { 3, 3 }, { 2, 2 } };
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            const unsigned x1 = (x + 1) % w, y1 = (y + 1) % h;
            unsigned lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 }, any = 0;
            for (unsigned dv = 0; dv < 4; dv++)
                for (unsigned du = 0; du < 4; du++) {
                    const uint32_t texel = t[(size_t)((y + h + dv - 1) % h) * w + (x + w + du - 1) % w];
                    if (texel >> 24 != 0xFFu) continue;
                    any = 1;
                    for (unsigned c = 0; c < 3; c++) {
                        const unsigned value = channel_of(texel, c * 8);
                        if (value < lo[c]) lo[c] = value;
                        if (value > hi[c]) hi[c] = value;
                    }
                }
            for (unsigned k = 0; k < 5; k++) {
                const unsigned fx = frac[k][0], fy = frac[k][1];
                const unsigned weight[4] = { (4 - fx) * (4 - fy), fx * (4 - fy), (4 - fx) * fy, fx * fy };
                const uint32_t texel[4] = { t[(size_t)y * w + x], t[(size_t)y * w + x1], t[(size_t)y1 * w + x], t[(size_t)y1 * w + x1] };
                unsigned alpha = 0, bad = 0;
                for (unsigned i = 0; i < 4; i++) alpha += weight[i] * (texel[i] >> 24);
                if (alpha < 2040u || !any) continue;
                for (unsigned c = 0; c < 3; c++) {
                    unsigned sum = 8;
                    for (unsigned i = 0; i < 4; i++) sum += weight[i] * channel_of(texel[i], c * 8);
                    sum /= 16;
                    bad |= sum + 2 < lo[c] || sum > hi[c] + 2;
                }
                out->visible++;
                out->contaminated += bad;
            }
        }
}

static fringe_t measure_chain(const uint32_t* chain, unsigned w, unsigned h, unsigned levels) {
    fringe_t f = { 0, 0 };
    for (unsigned i = 0; i < levels; i++) {
        unsigned lw, lh;
        d3dt_mip_size(w, h, i, &lw, &lh);
        measure_level(chain, lw, lh, &f);
        chain += (size_t)lw * lh;
    }
    return f;
}

/* A 64x64 leaf cluster in the colours of the Industrial Jungle's foliage (palette 2: leaf 617D18, shade 3B5A10), the rest
 * transparent with the colour that key texels hold. */
static void leaf_texture(uint32_t* t, uint32_t key) {
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            const int a = (x - 22) * (x - 22) + (y - 30) * (y - 30), b = (x - 44) * (x - 44) + (y - 40) * (y - 40);
            const int stem = x > 30 && x < 34 && y > 40;
            t[y * 64 + x] = a < 150 || b < 90 || stem ? 0xFF000000u | ((x + y) & 4 ? 0x617D18u : 0x3B5A10u) : key & 0xFFFFFFu;
        }
}

static uint32_t g_leaf[64 * 64 * 4 / 3 + 64];

static void test_key_fringe(void) {
    static const uint32_t keys[] = { 0x0000FFu, 0x428484u, 0x000000u };
    for (unsigned k = 0; k < 3; k++) {
        const unsigned levels = d3dt_mip_count(64, 64);
        fringe_t f;
        leaf_texture(g_leaf, keys[k]);
        d3dt_build_mips(g_leaf, 64, 64, levels, D3DT_ALPHA_BINARY);
        f = measure_chain(g_leaf, 64, 64, levels);
        printf("texture_simd_tests: leaf cluster over key %06X: %lu visible samples, %lu contaminated\n", (unsigned)keys[k], f.visible, f.contaminated);
        CHECK(f.visible > 1000 && f.contaminated == 0);
    }
}

/* A graded-alpha leaf cluster over a key colour: its mip chain must not bleed the transparent colour either. */
static void test_blended_fringe(void) {
    static const uint32_t keys[] = { 0x0000FFu, 0x428484u, 0xFFFF00u };
    for (unsigned k = 0; k < 3; k++) {
        const unsigned levels = d3dt_mip_count(64, 64);
        fringe_t f;
        leaf_texture(g_leaf, keys[k]);
        for (unsigned i = 0; i < 64 * 64; i++)
            if (g_leaf[i] >> 24 == 0xFFu) g_leaf[i] = 0xFF617D18u;
        g_leaf[30 * 64 + 24] = 0x80617D18u;
        CHECK(d3dt_alpha_kind(g_leaf, 64 * 64) == D3DT_ALPHA_BLENDED);
        d3dt_build_mips(g_leaf, 64, 64, levels, D3DT_ALPHA_BLENDED);
        f = measure_chain(g_leaf, 64, 64, levels);
        printf("texture_simd_tests: graded leaf cluster over key %06X: %lu visible samples, %lu contaminated\n",
               (unsigned)keys[k], f.visible, f.contaminated);
        CHECK(f.visible > 800 && f.contaminated == 0);
    }
}

static uint32_t reference_fill(const uint32_t* t, unsigned stride, unsigned w, unsigned h, int wrap, unsigned x, unsigned y) {
    unsigned sum[3] = { 0, 0, 0 }, n = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int u = (int)x + dx, v = (int)y + dy;
            uint32_t texel;
            if (wrap) u = (u + (int)w) % (int)w, v = (v + (int)h) % (int)h;
            else if (u < 0 || v < 0 || u >= (int)w || v >= (int)h) continue;
            texel = t[(size_t)v * stride + u];
            if (texel >> 24 != 0xFFu) continue;
            for (unsigned c = 0; c < 3; c++) sum[c] += channel_of(texel, c * 8);
            n++;
        }
    if (!n) return t[(size_t)y * stride + x];
    return (sum[2] + n / 2) / n << 16 | (sum[1] + n / 2) / n << 8 | (sum[0] + n / 2) / n;
}

/* Alpha and opaque texels never change; a transparent texel becomes the mean of the opaque ones around it, and only inside
 * the box it is given. */
static void test_fill_transparent(void) {
    static uint32_t before[40 * 40], after[40 * 40];
    unsigned bad = 0, changed = 0;
    for (unsigned k = 0; k < 400; k++) {
        const unsigned w = 1u + next_random() % 17u, h = 1u + next_random() % 17u, stride = 40, pad = next_random() % 4u;
        const int wrap = (int)(k & 1u);
        for (unsigned i = 0; i < 40 * 40; i++) {
            const unsigned roll = next_random() % (3u + k % 5u);
            before[i] = roll == 0 ? 0xFF000000u | (next_random() & 0xFFFFFFu) : (next_random() & 0xFFFFFFu);
        }
        memcpy(after, before, sizeof before);
        g_reverse_bands = 1u + k % 5u;
        d3dt_fill_transparent(after + (size_t)pad * stride + pad, stride, w, h, wrap, k % 3 == 2 ? reverse_split : NULL);
        for (unsigned y = 0; y < 40; y++)
            for (unsigned x = 0; x < 40; x++) {
                const size_t i = (size_t)y * stride + x;
                const int inside = x >= pad && x < pad + w && y >= pad && y < pad + h;
                uint32_t want = before[i];
                if (inside && before[i] >> 24 == 0) want = reference_fill(before + (size_t)pad * stride + pad, stride, w, h, wrap, x - pad, y - pad);
                bad |= after[i] >> 24 != before[i] >> 24;
                bad |= after[i] != want;
                changed += after[i] != before[i];
            }
    }
    CHECK(bad == 0);
    CHECK(changed > 1000);
}

/* Colours that are legitimately blue stay: only what is transparent changes. */
static void test_blue_material(void) {
    static uint32_t t[16 * 16];
    fringe_t f = { 0, 0 };
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) t[y * 16 + x] = x > 3 && x < 12 && y > 3 && y < 12 ? 0xFF1030F0u : 0x00FF00FFu;
    d3dt_fill_transparent(t, 16, 16, 16, 0, NULL);
    CHECK(t[8 * 16 + 8] == 0xFF1030F0u && t[8 * 16 + 3] == 0x001030F0u && t[0] == 0x00FF00FFu && t[8 * 16 + 2] == 0x00FF00FFu);
    measure_level(t, 16, 16, &f);
    CHECK(f.visible > 0 && f.contaminated == 0);
}

/* The Industrial Jungle's own foliage, when JPT_FRINGE_TEXTURES names a dump of it: a count, then per texture its width,
 * height and BGRA texels, key texels alpha 0 with their palette colour. */
static void test_real_foliage(void) {
    const char* path = getenv("JPT_FRINGE_TEXTURES");
    FILE* f = path ? fopen(path, "rb") : NULL;
    static uint32_t chain[256 * 256 * 4 / 3 + 64], input[256 * 256];
    uint32_t count = 0, w, h;
    unsigned long textures = 0, opaque_changed = 0;
    fringe_t total = { 0, 0 };
    if (!f) return;
    if (fread(&count, 4, 1, f) != 1) count = 0;
    while (count-- && fread(&w, 4, 1, f) == 1 && fread(&h, 4, 1, f) == 1 && w <= 256 && h <= 256 && fread(input, 4, (size_t)w * h, f) == (size_t)w * h) {
        const unsigned levels = d3dt_mip_count(w, h);
        fringe_t one;
        memcpy(chain, input, (size_t)w * h * 4u);
        d3dt_build_mips(chain, w, h, levels, d3dt_alpha_kind(chain, (size_t)w * h));
        one = measure_chain(chain, w, h, levels);
        total.visible += one.visible;
        total.contaminated += one.contaminated;
        for (size_t i = 0; i < (size_t)w * h; i++) opaque_changed += (input[i] >> 24) != (chain[i] >> 24) || (input[i] >> 24 == 0xFFu && input[i] != chain[i]);
        textures++;
    }
    fclose(f);
    printf("texture_simd_tests: %lu real foliage textures: %lu visible samples, %lu contaminated (%.4f%%), %lu level-0 texels with changed alpha or opaque colour\n",
           textures, total.visible, total.contaminated, total.visible ? 100.0 * (double)total.contaminated / (double)total.visible : 0.0, opaque_changed);
    CHECK(textures > 0 && total.contaminated == 0 && opaque_changed == 0);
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
    test_key_fringe();
    test_blended_fringe();
    test_fill_transparent();
    test_blue_material();
    test_real_foliage();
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
