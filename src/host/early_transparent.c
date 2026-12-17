#include "early_transparent.h"

#include <stdlib.h>
#include <string.h>

#include "guest_abi.h"
#include "perf_sections.h"
#include "polygon_partition.h"

#define MAX_POLYGONS 0x40000u

typedef struct {
    uint32_t far_z, polygon;
} item_t;

static item_t* s_items;
static uint32_t s_cap;
static early_transparent_draw_fn s_draw;
static early_transparent_stats_t s_stats;

static inline uint32_t rd32(const uint8_t* m, uint32_t va) {
    uint32_t v;
    memcpy(&v, m + va, 4);
    return v;
}

static int far_first(const void* a, const void* b) {
    const item_t *x = (const item_t*)a, *y = (const item_t*)b;
    if (x->far_z != y->far_z) return x->far_z > y->far_z ? -1 : 1;
    return x->polygon < y->polygon ? -1 : x->polygon > y->polygon;
}

static int reserve(uint32_t n) {
    item_t* grown;
    if (n <= s_cap) return 1;
    grown = (item_t*)realloc(s_items, (size_t)n * sizeof *grown);
    if (!grown) return 0;
    s_items = grown;
    s_cap = n;
    return 1;
}

uint32_t early_transparent_pass(uint8_t* m, uint32_t list, early_transparent_draw_fn draw, void* ctx) {
    const uint32_t n = rd32(m, list), base = rd32(m, list + 4);
    uint32_t eligible = 0, drawn = 0;
    if (!n || n > MAX_POLYGONS || (uint64_t)base + (uint64_t)n * EARLY_TRANSPARENT_POLYGON_SIZE > 0x100000000ull || !reserve(n))
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = base + i * EARLY_TRANSPARENT_POLYGON_SIZE;
        if (!m[p + EARLY_TRANSPARENT_ACCEPT] || m[p + EARLY_TRANSPARENT_PRERASTERIZED] ||
            rd32(m, p + EARLY_TRANSPARENT_HARDWARE_TYPE) != EARLY_TRANSPARENT_TYPE || rd32(m, p) < 3u)
            continue;
        s_items[eligible].far_z = rd32(m, p + EARLY_TRANSPARENT_MAX_Z);
        s_items[eligible++].polygon = p;
    }
    /* Far to near: the filtered edges that pass the alpha test blend over what lies behind them, as in the sort. */
    qsort(s_items, eligible, sizeof *s_items, far_first);
    for (uint32_t i = 0; i < eligible; i++) {
        const uint32_t p = s_items[i].polygon;
        /* Drawn as the sort would draw it (not yet prerasterized: no prerasterized depth bias), then left out of it. */
        if (!draw(p, ctx)) continue;
        m[p + EARLY_TRANSPARENT_PRERASTERIZED] = 1;
        drawn++;
    }
    s_stats.polygons += n;
    s_stats.eligible += eligible;
    s_stats.drawn += drawn;
    s_stats.refused += eligible - drawn;
    if (n > s_stats.largest) s_stats.largest = n;
    return drawn;
}

static void prepass(uint32_t list) {
    const int64_t begin = perf_section_begin();
    s_stats.calls++;
    early_transparent_pass((uint8_t*)ADDR(0), list, s_draw, NULL);
    s_stats.ms += perf_section_ms(begin, perf_section_begin());
}

void early_transparent_install(early_transparent_draw_fn draw) {
    s_draw = draw;
    polygon_partition_prepass = s_draw ? prepass : NULL;
    if (draw) host_log("renderer", "regular transparent polygons before the depth sort: on");
}

void early_transparent_stats(early_transparent_stats_t* out) { *out = s_stats; }

void early_transparent_reset_stats(void) { memset(&s_stats, 0, sizeof s_stats); }
