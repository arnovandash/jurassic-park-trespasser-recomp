#include "resource_workers.h"

#include <string.h>

static jpt_worker_pool_t* s_pool;

int rw_start(unsigned threads) {
    jpt_wp_config_t cfg;
    if (s_pool) return 1;
    cfg.threads = threads;
    cfg.max_jobs = JPT_WP_MAX_JOBS;
    s_pool = jpt_wp_create(&cfg);
    return s_pool != NULL;
}

void rw_stop(void) {
    jpt_wp_destroy(s_pool);
    s_pool = NULL;
}

jpt_worker_pool_t* rw_pool(void) { return s_pool; }

unsigned rw_threads(void) { return jpt_wp_threads(s_pool); }

static rw_split_stats_t s_split;

unsigned rw_split_bands(unsigned rows, size_t texels_per_row, unsigned threads) {
    const size_t work = (size_t)rows * texels_per_row;
    size_t bands = threads + 1u;
    if (!threads || work < 2u * RW_BAND_TEXELS) return 1;
    if (bands > work / RW_BAND_TEXELS) bands = work / RW_BAND_TEXELS;
    if (bands > RW_MAX_BANDS) bands = RW_MAX_BANDS;
    if (bands > rows) bands = rows;
    return bands ? (unsigned)bands : 1u;
}

typedef struct {
    rw_rows_fn fn;
    void* ctx;
    unsigned band, first, end;
} rw_band_t;

static void run_band(void* p) {
    const rw_band_t* b = (const rw_band_t*)p;
    b->fn(b->ctx, b->band, b->first, b->end);
}

void rw_split_rows(unsigned rows, size_t texels_per_row, rw_rows_fn fn, void* ctx) {
    jpt_worker_pool_t* pool = s_pool;
    const unsigned n = pool ? rw_split_bands(rows, texels_per_row, jpt_wp_threads(pool)) : 1u;
    rw_band_t bands[RW_MAX_BANDS];
    jpt_wp_job_t* jobs[RW_MAX_BANDS] = { NULL };
    s_split.calls++;
    if (n < 2) {
        fn(ctx, 0, 0, rows);
        return;
    }
    s_split.split_calls++;
    s_split.bands += n;
    for (unsigned i = 0; i < n; i++) {
        bands[i].fn = fn;
        bands[i].ctx = ctx;
        bands[i].band = i;
        bands[i].first = (unsigned)((unsigned long long)rows * i / n);
        bands[i].end = (unsigned)((unsigned long long)rows * (i + 1u) / n);
        if (i) jobs[i] = jpt_wp_submit(pool, 0, run_band, &bands[i]);
    }
    run_band(&bands[0]);
    for (unsigned i = 1; i < n; i++) {
        if (!jobs[i]) {
            run_band(&bands[i]);
            continue;
        }
        jpt_wp_wait(pool, jobs[i]);
        jpt_wp_release(pool, jobs[i]);
    }
}

void rw_take_split_stats(rw_split_stats_t* out) {
    *out = s_split;
    memset(&s_split, 0, sizeof s_split);
}
