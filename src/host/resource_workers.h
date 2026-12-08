/* The process's worker threads for shader compilation and pipeline prewarming (Performance optimizations). Started on
 * the guest thread; every caller falls back to doing the work itself when they are off. */
#ifndef JPT_RESOURCE_WORKERS_H
#define JPT_RESOURCE_WORKERS_H

#include "jpt_worker_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 when workers run. Starting twice keeps the first pool. */
int rw_start(unsigned threads);
void rw_stop(void);
jpt_worker_pool_t* rw_pool(void);
unsigned rw_threads(void);

/* Rows [0, rows) split in bands of at least RW_BAND_TEXELS of work, the calling thread taking the first band and any band
 * no worker has started; returns once every row ran. Bands must touch disjoint memory. One band (run here) when the
 * workers are off or the work is small. Matches d3dt_split_fn. */
#define RW_MAX_BANDS 8u
#define RW_BAND_TEXELS 16384u
typedef void (*rw_rows_fn)(void* ctx, unsigned band, unsigned first, unsigned end);
void rw_split_rows(unsigned rows, size_t texels_per_row, rw_rows_fn fn, void* ctx);
unsigned rw_split_bands(unsigned rows, size_t texels_per_row, unsigned threads);

typedef struct {
    unsigned long long calls, split_calls, bands;
} rw_split_stats_t;
/* Totals since the last take, then zeroed. Guest thread only, like rw_split_rows. */
void rw_take_split_stats(rw_split_stats_t* out);

#ifdef __cplusplus
}
#endif

#endif
