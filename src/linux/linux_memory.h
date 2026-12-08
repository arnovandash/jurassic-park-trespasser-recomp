/* Host and guest memory as the 64-bit host sees it, and the budget a host cache may take from it. Sampled at most once a
 * second on the presenting thread. */
#ifndef LINUX_MEMORY_H
#define LINUX_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#include "guest_memory.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LX_CACHE_BUDGET_FLOOR (512ull << 20)
#define LX_CACHE_BUDGET_CEILING (8ull << 30)

typedef struct {
    uint64_t ram_total, ram_available;
    /* Resident set and its peak; private: Windows' commit charge, Linux's anonymous resident pages. */
    uint64_t process, process_peak, process_private;
    gm_usage_t guest;
    uint64_t gpu_budget, gpu_usage; /* 0: the renderer cannot tell */
} lx_memory_t;

/* A sixteenth of the RAM within 512 MB..8 GB: 8 GB gives 512 MB, 128 GB and more give 8 GB. */
uint64_t lx_memory_cache_budget(uint64_t ram_total);
/* Low memory starts below a tenth of the RAM available (2 GB at most) and ends above one and a half times that, so a
 * reading near the line does not flip it every second. */
int lx_memory_low(int was_low, uint64_t available, uint64_t total);
/* The budget a host cache may hold now: its floor while memory is low. */
uint64_t lx_memory_budget_now(uint64_t ram_total, int low);

/* The renderer's video memory: its budget and use (lx_gpu_ops_t.memory). */
typedef int (*lx_gpu_memory_fn)(uint64_t* budget, uint64_t* usage);

/* 1 when the RAM figures were read; the others stay 0 where the system or renderer does not give them. */
int lx_memory_read(lx_memory_t* out, lx_gpu_memory_fn gpu);
void lx_memory_format(const lx_memory_t* m, int low, char* out, size_t cap);
/* Whether memory is low at this moment, from any thread. */
int lx_memory_low_now(void);

/* Samples once a second, logs the first sample, every change into or out of low memory and every 10 s. */
void lx_memory_frame(double now_ms, lx_gpu_memory_fn gpu);
unsigned lx_memory_samples(void);
/* Peaks and the least RAM available since the last reset. */
void lx_memory_log_summary(void);
void lx_memory_reset(void);

#ifdef __cplusplus
}
#endif

#endif
