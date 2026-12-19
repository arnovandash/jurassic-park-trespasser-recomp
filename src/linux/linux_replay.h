/* Parts of a long draw batch are replayed on a thread of their own while the guest keeps
 * recording. The renderer is never entered by two threads: every operation that changes it waits for the job first.
 * JPT_REPLAY_THREAD=0 turns it off for comparisons. */
#ifndef JPT_LINUX_REPLAY_H
#define JPT_LINUX_REPLAY_H

#include <stdint.h>

#include "linux_d3d.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned long long jobs, waits;
    double waited_ms, busy_ms;
} lx_replay_stats_t;

/* Whether the thread is asked for; it still needs a renderer that takes recorded draws and four processors. */
int lx_replay_requested(void);
/* -1: on unless JPT_REPLAY_THREAD=0 (the default). */
void lx_replay_enable(int on);
/* `real` itself while off, NULL or without a thread; otherwise a table that waits before every changing operation. */
const lx_gpu_ops_t* lx_replay_wrap(const lx_gpu_ops_t* real);
/* The renderer behind `gpu` for a job to call, NULL when `gpu` is not the waiting table. */
const lx_gpu_ops_t* lx_replay_real(const lx_gpu_ops_t* gpu);
int lx_replay_idle(void);
/* Only while idle. */
void lx_replay_submit(void (*job)(void* arg), void* arg);
/* Returns once no job runs; also required before any use of the renderer that bypasses the table. */
void lx_replay_wait(void);
void lx_replay_stop(void);
void lx_replay_stats(lx_replay_stats_t* out);

#ifdef __cplusplus
}
#endif
#endif
