/* A small bounded pool of worker threads for resource preparation (texture conversion, mipmaps, shader and pipeline
 * builds). Jobs only touch the memory their owner hands them; they never run guest code. A job that has not started
 * when its owner needs it runs on the owner's thread instead, so a wait never depends on a free worker. */
#ifndef JPT_WORKER_POOL_H
#define JPT_WORKER_POOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JPT_WP_MAX_THREADS 4u
#define JPT_WP_MAX_JOBS 64u

typedef struct jpt_worker_pool jpt_worker_pool_t;
typedef struct jpt_wp_job jpt_wp_job_t;
typedef void (*jpt_wp_fn)(void* ctx);

typedef struct {
    unsigned threads;   /* 0: jpt_wp_auto_threads */
    unsigned max_jobs;  /* queued and running jobs at once; 0 or more than JPT_WP_MAX_JOBS: JPT_WP_MAX_JOBS */
} jpt_wp_config_t;

typedef struct {
    unsigned threads;
    unsigned long long submitted, deduplicated, rejected, run_on_workers, run_inline, cancelled, waits;
    unsigned queue_high_water;
    double worker_busy_ms, wait_ms;
    /* Per worker: jobs run and time busy; idle is wall_ms minus busy. */
    unsigned long long worker_jobs[JPT_WP_MAX_THREADS];
    double worker_ms[JPT_WP_MAX_THREADS];
    /* Jobs the submitter ran itself: their time. Queued to started (all jobs that ran) and the longest job. */
    double inline_ms, start_wait_ms, start_wait_max_ms, job_max_ms;
    /* Since the pool started. */
    double wall_ms;
} jpt_wp_stats_t;

/* Workers for this many logical processors: the guest, render and audio threads keep a core each. */
unsigned jpt_wp_auto_threads(unsigned logical_processors);
unsigned jpt_wp_logical_processors(void);

/* NULL when out of memory or when no worker thread could start. */
jpt_worker_pool_t* jpt_wp_create(const jpt_wp_config_t* cfg);
/* Cancels queued jobs, waits for running ones and joins the threads. Handles still held become invalid. */
void jpt_wp_destroy(jpt_worker_pool_t* p);
unsigned jpt_wp_threads(const jpt_worker_pool_t* p);

/* A held handle, or NULL when the pool is full (the caller does the work itself). A nonzero key that a queued or
 * running job already has returns that job, whose ctx is the first submitter's. */
jpt_wp_job_t* jpt_wp_submit(jpt_worker_pool_t* p, uint64_t key, jpt_wp_fn run, void* ctx);
void* jpt_wp_job_ctx(const jpt_wp_job_t* job);
/* Runs the job here if no worker has taken it, else waits for it. JPT_WP_RAN_HERE or JPT_WP_RAN_ON_WORKER when it ran,
 * 0 when it was cancelled. */
enum { JPT_WP_RAN_ON_WORKER = 1, JPT_WP_RAN_HERE = 2 };
int jpt_wp_wait(jpt_worker_pool_t* p, jpt_wp_job_t* job);
/* 1 when the job had not started and now never will; 0 when it is running or done. */
int jpt_wp_cancel(jpt_worker_pool_t* p, jpt_wp_job_t* job);
int jpt_wp_finished(jpt_worker_pool_t* p, const jpt_wp_job_t* job);
/* Drops the handle; ctx must stay valid until the job finished or was cancelled. */
void jpt_wp_release(jpt_worker_pool_t* p, jpt_wp_job_t* job);

void jpt_wp_get_stats(jpt_worker_pool_t* p, jpt_wp_stats_t* out);

#ifdef __cplusplus
}
#endif

#endif
