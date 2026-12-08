#include "jpt_worker_pool.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
typedef SRWLOCK wp_lock_t;
typedef CONDITION_VARIABLE wp_cond_t;
typedef HANDLE wp_thread_t;
static void lock_init(wp_lock_t* l) { InitializeSRWLock(l); }
static void lock_free(wp_lock_t* l) { (void)l; }
static void lock_take(wp_lock_t* l) { AcquireSRWLockExclusive(l); }
static void lock_give(wp_lock_t* l) { ReleaseSRWLockExclusive(l); }
static void cond_init(wp_cond_t* c) { InitializeConditionVariable(c); }
static void cond_free(wp_cond_t* c) { (void)c; }
static void cond_wait(wp_cond_t* c, wp_lock_t* l) { SleepConditionVariableSRW(c, l, INFINITE, 0); }
static void cond_wake_all(wp_cond_t* c) { WakeAllConditionVariable(c); }
static int64_t now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (int64_t)((double)t.QuadPart * 1e9 / (double)f.QuadPart);
}
unsigned jpt_wp_logical_processors(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (unsigned)si.dwNumberOfProcessors : 1u;
}
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
typedef pthread_mutex_t wp_lock_t;
typedef pthread_cond_t wp_cond_t;
typedef pthread_t wp_thread_t;
static void lock_init(wp_lock_t* l) { pthread_mutex_init(l, NULL); }
static void lock_free(wp_lock_t* l) { pthread_mutex_destroy(l); }
static void lock_take(wp_lock_t* l) { pthread_mutex_lock(l); }
static void lock_give(wp_lock_t* l) { pthread_mutex_unlock(l); }
static void cond_init(wp_cond_t* c) { pthread_cond_init(c, NULL); }
static void cond_free(wp_cond_t* c) { pthread_cond_destroy(c); }
static void cond_wait(wp_cond_t* c, wp_lock_t* l) { pthread_cond_wait(c, l); }
static void cond_wake_all(wp_cond_t* c) { pthread_cond_broadcast(c); }
static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
unsigned jpt_wp_logical_processors(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
}
#endif

enum { JOB_FREE, JOB_QUEUED, JOB_RUNNING, JOB_DONE, JOB_CANCELLED };

struct jpt_wp_job {
    int state;
    unsigned refs;
    uint64_t key, order;
    int64_t queued_at;
    jpt_wp_fn run;
    void* ctx;
};

typedef struct {
    jpt_worker_pool_t* pool;
    unsigned index;
} wp_worker_arg_t;

struct jpt_worker_pool {
    wp_lock_t lock;
    wp_cond_t work, done;
    wp_thread_t threads[JPT_WP_MAX_THREADS];
    unsigned thread_count, max_jobs, live, queued;
    int stop;
    uint64_t next_order;
    jpt_wp_job_t jobs[JPT_WP_MAX_JOBS];
    jpt_wp_stats_t stats;
    int64_t created_at;
    wp_worker_arg_t args[JPT_WP_MAX_THREADS];
};

static double ms_between(int64_t a, int64_t b) { return b > a ? (double)(b - a) / 1e6 : 0.0; }

unsigned jpt_wp_auto_threads(unsigned logical_processors) {
    unsigned n = logical_processors > 3u ? logical_processors - 3u : 1u;
    return n > 3u ? 3u : n;
}

/* Caller holds the lock. */
static void recycle(jpt_worker_pool_t* p, jpt_wp_job_t* j) {
    if (j->refs || (j->state != JOB_DONE && j->state != JOB_CANCELLED)) return;
    j->state = JOB_FREE;
    p->live--;
}

static jpt_wp_job_t* oldest_queued(jpt_worker_pool_t* p) {
    jpt_wp_job_t* best = NULL;
    for (unsigned i = 0; i < JPT_WP_MAX_JOBS; i++)
        if (p->jobs[i].state == JOB_QUEUED && (!best || p->jobs[i].order < best->order)) best = &p->jobs[i];
    return best;
}

/* Caller holds the lock; returns with it held. worker: 1 + the worker's index, 0 for the submitter. */
static void run_job(jpt_worker_pool_t* p, jpt_wp_job_t* j, unsigned worker) {
    int64_t start, end, queued_at = j->queued_at;
    double ran_ms, waited_ms;
    j->state = JOB_RUNNING;
    p->queued--;
    lock_give(&p->lock);
    start = now_ns();
    j->run(j->ctx);
    end = now_ns();
    lock_take(&p->lock);
    j->state = JOB_DONE;
    ran_ms = ms_between(start, end);
    waited_ms = ms_between(queued_at, start);
    p->stats.start_wait_ms += waited_ms;
    if (waited_ms > p->stats.start_wait_max_ms) p->stats.start_wait_max_ms = waited_ms;
    if (ran_ms > p->stats.job_max_ms) p->stats.job_max_ms = ran_ms;
    if (worker) {
        p->stats.run_on_workers++;
        p->stats.worker_busy_ms += ran_ms;
        p->stats.worker_jobs[worker - 1u]++;
        p->stats.worker_ms[worker - 1u] += ran_ms;
    } else {
        p->stats.run_inline++;
        p->stats.inline_ms += ran_ms;
    }
    cond_wake_all(&p->done);
    recycle(p, j);
}

#ifdef _WIN32
static unsigned __stdcall worker_main(void* arg)
#else
static void* worker_main(void* arg)
#endif
{
    const wp_worker_arg_t* self = (const wp_worker_arg_t*)arg;
    jpt_worker_pool_t* p = self->pool;
    const unsigned index = self->index;
    lock_take(&p->lock);
    for (;;) {
        jpt_wp_job_t* j = NULL;
        while (!p->stop && !(j = oldest_queued(p))) cond_wait(&p->work, &p->lock);
        if (p->stop || !j) break;
        run_job(p, j, index + 1u);
    }
    lock_give(&p->lock);
    return 0;
}

static int start_thread(jpt_worker_pool_t* p, unsigned i) {
    p->args[i].pool = p;
    p->args[i].index = i;
#ifdef _WIN32
    uintptr_t h = _beginthreadex(NULL, 0, worker_main, &p->args[i], 0, NULL);
    if (!h) return 0;
    p->threads[i] = (HANDLE)h;
    /* Below the game, render and audio threads: preparation must never take their time. */
    SetThreadPriority(p->threads[i], THREAD_PRIORITY_BELOW_NORMAL);
    return 1;
#else
    return pthread_create(&p->threads[i], NULL, worker_main, &p->args[i]) == 0;
#endif
}

static void join_thread(wp_thread_t t) {
#ifdef _WIN32
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
#else
    pthread_join(t, NULL);
#endif
}

jpt_worker_pool_t* jpt_wp_create(const jpt_wp_config_t* cfg) {
    jpt_worker_pool_t* p = (jpt_worker_pool_t*)calloc(1, sizeof *p);
    unsigned want = cfg && cfg->threads ? cfg->threads : jpt_wp_auto_threads(jpt_wp_logical_processors());
    if (!p) return NULL;
    if (want > JPT_WP_MAX_THREADS) want = JPT_WP_MAX_THREADS;
    p->max_jobs = cfg && cfg->max_jobs && cfg->max_jobs <= JPT_WP_MAX_JOBS ? cfg->max_jobs : JPT_WP_MAX_JOBS;
    lock_init(&p->lock);
    cond_init(&p->work);
    cond_init(&p->done);
    p->created_at = now_ns();
    for (unsigned i = 0; i < want && start_thread(p, i); i++) p->thread_count++;
    p->stats.threads = p->thread_count;
    if (!p->thread_count) {
        jpt_wp_destroy(p);
        return NULL;
    }
    return p;
}

void jpt_wp_destroy(jpt_worker_pool_t* p) {
    if (!p) return;
    lock_take(&p->lock);
    for (unsigned i = 0; i < JPT_WP_MAX_JOBS; i++)
        if (p->jobs[i].state == JOB_QUEUED) {
            p->jobs[i].state = JOB_CANCELLED;
            p->queued--;
            p->stats.cancelled++;
        }
    p->stop = 1;
    cond_wake_all(&p->work);
    cond_wake_all(&p->done);
    lock_give(&p->lock);
    for (unsigned i = 0; i < p->thread_count; i++) join_thread(p->threads[i]);
    cond_free(&p->done);
    cond_free(&p->work);
    lock_free(&p->lock);
    free(p);
}

unsigned jpt_wp_threads(const jpt_worker_pool_t* p) { return p ? p->thread_count : 0u; }

jpt_wp_job_t* jpt_wp_submit(jpt_worker_pool_t* p, uint64_t key, jpt_wp_fn run, void* ctx) {
    jpt_wp_job_t* j = NULL;
    if (!p || !run) return NULL;
    lock_take(&p->lock);
    if (key)
        for (unsigned i = 0; i < JPT_WP_MAX_JOBS; i++) {
            jpt_wp_job_t* c = &p->jobs[i];
            if ((c->state == JOB_QUEUED || c->state == JOB_RUNNING) && c->key == key) {
                c->refs++;
                p->stats.deduplicated++;
                lock_give(&p->lock);
                return c;
            }
        }
    if (!p->stop && p->live < p->max_jobs)
        for (unsigned i = 0; i < JPT_WP_MAX_JOBS && !j; i++)
            if (p->jobs[i].state == JOB_FREE) j = &p->jobs[i];
    if (!j) {
        p->stats.rejected++;
        lock_give(&p->lock);
        return NULL;
    }
    j->state = JOB_QUEUED;
    j->refs = 1;
    j->key = key;
    j->order = ++p->next_order;
    j->queued_at = now_ns();
    j->run = run;
    j->ctx = ctx;
    p->live++;
    p->queued++;
    p->stats.submitted++;
    if (p->queued > p->stats.queue_high_water) p->stats.queue_high_water = p->queued;
    cond_wake_all(&p->work);
    lock_give(&p->lock);
    return j;
}

void* jpt_wp_job_ctx(const jpt_wp_job_t* job) { return job ? job->ctx : NULL; }

int jpt_wp_wait(jpt_worker_pool_t* p, jpt_wp_job_t* job) {
    int ran, here = 0;
    if (!p || !job) return 0;
    lock_take(&p->lock);
    if (job->state == JOB_QUEUED) {
        run_job(p, job, 0u);
        here = 1;
    } else if (job->state == JOB_RUNNING) {
        int64_t start = now_ns();
        p->stats.waits++;
        while (job->state == JOB_RUNNING) cond_wait(&p->done, &p->lock);
        p->stats.wait_ms += ms_between(start, now_ns());
    }
    ran = job->state == JOB_DONE ? (here ? JPT_WP_RAN_HERE : JPT_WP_RAN_ON_WORKER) : 0;
    lock_give(&p->lock);
    return ran;
}

int jpt_wp_cancel(jpt_worker_pool_t* p, jpt_wp_job_t* job) {
    int cancelled = 0;
    if (!p || !job) return 0;
    lock_take(&p->lock);
    if (job->state == JOB_QUEUED && job->refs <= 1) {
        job->state = JOB_CANCELLED;
        p->queued--;
        p->stats.cancelled++;
        cancelled = 1;
    } else if (job->state == JOB_CANCELLED) {
        cancelled = 1;
    }
    lock_give(&p->lock);
    return cancelled;
}

int jpt_wp_finished(jpt_worker_pool_t* p, const jpt_wp_job_t* job) {
    int done;
    if (!p || !job) return 1;
    lock_take(&p->lock);
    done = job->state == JOB_DONE || job->state == JOB_CANCELLED;
    lock_give(&p->lock);
    return done;
}

void jpt_wp_release(jpt_worker_pool_t* p, jpt_wp_job_t* job) {
    if (!p || !job) return;
    lock_take(&p->lock);
    if (job->refs) job->refs--;
    recycle(p, job);
    lock_give(&p->lock);
}

void jpt_wp_get_stats(jpt_worker_pool_t* p, jpt_wp_stats_t* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!p) return;
    lock_take(&p->lock);
    *out = p->stats;
    out->wall_ms = ms_between(p->created_at, now_ns());
    lock_give(&p->lock);
}
