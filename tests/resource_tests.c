/*
 * Resource workers and caches (headless, the same source runs on Linux): the worker pool's lifetime, deduplication,
 * bounds, cancellation and inline runs; the shader/pipeline cache file's validation; and the threaded frame metrics
 * (overlapping Present, queue high water by packet and by frame).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

#include "ddraw/d3d_translate.h"
#include "frame_metrics.h"
#include "jpt_blob_cache.h"
#include "jpt_fs.h"
#include "jpt_render_queue.h"
#include "jpt_worker_pool.h"
#include "resource_workers.h"

static int g_checks, g_failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        g_checks++;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            g_failures++;                                                                                              \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

/* ---- the worker pool ---- */

static volatile long g_gate_open;
static volatile long g_gates_inside;

static void atomic_add(volatile long* v, long n) {
#ifdef _WIN32
    InterlockedExchangeAdd(v, n);
#else
    __atomic_fetch_add(v, n, __ATOMIC_SEQ_CST);
#endif
}

static long atomic_get(volatile long* v) {
#ifdef _WIN32
    return InterlockedCompareExchange(v, 0, 0);
#else
    return __atomic_load_n(v, __ATOMIC_SEQ_CST);
#endif
}

static void atomic_set(volatile long* v, long n) {
#ifdef _WIN32
    InterlockedExchange(v, n);
#else
    __atomic_store_n(v, n, __ATOMIC_SEQ_CST);
#endif
}

static void gate_job(void* ctx) {
    (void)ctx;
    atomic_add(&g_gates_inside, 1);
    while (!atomic_get(&g_gate_open)) sleep_ms(1);
}

static void count_job(void* ctx) { atomic_add((volatile long*)ctx, 1); }

/* Occupies every worker until open_gates(). */
static void close_gates(jpt_worker_pool_t* p, jpt_wp_job_t** held, unsigned n) {
    atomic_set(&g_gate_open, 0);
    atomic_set(&g_gates_inside, 0);
    for (unsigned i = 0; i < n; i++) held[i] = jpt_wp_submit(p, 0, gate_job, NULL);
    for (int spin = 0; spin < 5000 && atomic_get(&g_gates_inside) < (long)n; spin++) sleep_ms(1);
}

static void open_gates(jpt_worker_pool_t* p, jpt_wp_job_t** held, unsigned n) {
    atomic_set(&g_gate_open, 1);
    for (unsigned i = 0; i < n; i++) {
        jpt_wp_wait(p, held[i]);
        jpt_wp_release(p, held[i]);
    }
}

static void test_pool_lifecycle(void) {
    jpt_wp_config_t cfg = { 2, 0 };
    jpt_worker_pool_t* p;
    jpt_wp_job_t* held[2];
    jpt_wp_job_t* queued[4];
    jpt_wp_stats_t st;
    volatile long ran = 0;
    CHECK(jpt_wp_auto_threads(1) == 1 && jpt_wp_auto_threads(4) == 1 && jpt_wp_auto_threads(5) == 2 &&
              jpt_wp_auto_threads(8) == 3 && jpt_wp_auto_threads(64) == 3,
          "automatic worker count keeps three cores for the game, render and audio threads");
    CHECK(jpt_wp_logical_processors() >= 1, "processor count");
    p = jpt_wp_create(&cfg);
    CHECK(p && jpt_wp_threads(p) == 2, "two workers");
    if (!p) return;
    close_gates(p, held, 2);
    CHECK(atomic_get(&g_gates_inside) == 2, "both workers busy");
    for (int i = 0; i < 4; i++) queued[i] = jpt_wp_submit(p, 0, count_job, (void*)&ran);
    for (int i = 0; i < 4; i++) jpt_wp_release(p, queued[i]);
    atomic_set(&g_gate_open, 1);
    for (int i = 0; i < 2; i++) jpt_wp_release(p, held[i]);
    jpt_wp_destroy(p);
    CHECK(atomic_get(&ran) <= 4, "destroy cancels or finishes queued jobs, never runs one twice (%ld)", atomic_get(&ran));
    p = jpt_wp_create(&cfg);
    jpt_wp_get_stats(p, &st);
    CHECK(st.submitted == 0 && st.threads == 2, "fresh statistics");
    jpt_wp_destroy(p);
    jpt_wp_destroy(NULL);
}

static void test_pool_run_and_wait(void) {
    jpt_wp_config_t cfg = { 3, 0 };
    jpt_worker_pool_t* p = jpt_wp_create(&cfg);
    jpt_wp_job_t* jobs[48];
    volatile long counts[48];
    jpt_wp_stats_t st;
    int all_once = 1, handled = 0;
    if (!p) {
        CHECK(0, "pool");
        return;
    }
    for (int round = 0; round < 20; round++) {
        memset((void*)counts, 0, sizeof counts);
        for (int i = 0; i < 48; i++) jobs[i] = jpt_wp_submit(p, 0, count_job, (void*)&counts[i]);
        for (int i = 0; i < 48; i++) {
            if (jobs[i]) {
                jpt_wp_wait(p, jobs[i]);
                jpt_wp_release(p, jobs[i]);
                handled++;
            } else {
                counts[i] = 1;
            }
            if (counts[i] != 1) all_once = 0;
        }
    }
    jpt_wp_get_stats(p, &st);
    CHECK(all_once, "every job ran exactly once");
    CHECK(st.run_on_workers + st.run_inline == (unsigned long long)handled, "runs %llu + %llu == %d", st.run_on_workers,
          st.run_inline, handled);
    {
        unsigned long long on_workers = 0;
        double busy = 0.0;
        for (unsigned i = 0; i < JPT_WP_MAX_THREADS; i++) on_workers += st.worker_jobs[i], busy += st.worker_ms[i];
        CHECK(on_workers == st.run_on_workers && fabs(busy - st.worker_busy_ms) < 0.001,
              "the per-worker rows add up to the totals (%llu jobs of %llu, %.3f of %.3f ms)", on_workers, st.run_on_workers, busy,
              st.worker_busy_ms);
        CHECK(st.wall_ms > 0.0 && busy <= st.wall_ms * (double)st.threads + 1.0 && st.start_wait_max_ms >= 0.0 &&
                  st.start_wait_ms >= 0.0 && st.job_max_ms >= 0.0 && st.inline_ms >= 0.0,
              "busy time fits the wall time of the workers (%.3f of %.3f ms x %u)", busy, st.wall_ms, st.threads);
    }
    jpt_wp_destroy(p);
}

static void test_pool_dedup_bounds_cancel(void) {
    jpt_wp_config_t cfg = { 1, 6 };
    jpt_worker_pool_t* p = jpt_wp_create(&cfg);
    jpt_wp_job_t* held[1];
    jpt_wp_job_t *a, *b, *c, *extra[8];
    jpt_wp_stats_t st;
    volatile long ran_a = 0, ran_c = 0, ran_extra = 0;
    int refused = 0, accepted = 0;
    if (!p) {
        CHECK(0, "pool");
        return;
    }
    close_gates(p, held, 1);
    a = jpt_wp_submit(p, 42, count_job, (void*)&ran_a);
    b = jpt_wp_submit(p, 42, count_job, (void*)&ran_a);
    CHECK(a && a == b && jpt_wp_job_ctx(b) == (void*)&ran_a, "the same key while queued is one job");
    c = jpt_wp_submit(p, 0, count_job, (void*)&ran_c);
    CHECK(jpt_wp_cancel(p, c) == 1, "a queued job cancels");
    jpt_wp_release(p, c);
    CHECK(jpt_wp_cancel(p, a) == 0, "a job another holder shares is not cancelled");
    for (int i = 0; i < 8; i++) {
        extra[i] = jpt_wp_submit(p, 0, count_job, (void*)&ran_extra);
        if (extra[i]) accepted++;
        else refused++;
    }
    CHECK(refused > 0 && accepted + 2 <= 6, "the job bound refuses work (accepted %d, refused %d)", accepted, refused);
    CHECK(jpt_wp_wait(p, a) == JPT_WP_RAN_HERE, "a job no worker started runs on the waiting thread");
    jpt_wp_release(p, a);
    jpt_wp_release(p, b);
    open_gates(p, held, 1);
    for (int i = 0; i < 8; i++)
        if (extra[i]) {
            jpt_wp_wait(p, extra[i]);
            jpt_wp_release(p, extra[i]);
        }
    jpt_wp_get_stats(p, &st);
    CHECK(ran_a == 1 && ran_c == 0 && ran_extra == accepted, "ran a %ld, c %ld, extra %ld", ran_a, ran_c, ran_extra);
    CHECK(st.deduplicated == 1 && st.cancelled == 1 && st.rejected == (unsigned long long)refused, "statistics");
    CHECK(st.queue_high_water <= 6, "queue high water %u within the bound", st.queue_high_water);
    jpt_wp_destroy(p);
}

/* ---- the shader and pipeline cache file ---- */

static char g_dir[512];

static int make_test_dir(void) {
    const char* base;
#ifdef _WIN32
    char tmp[MAX_PATH];
    DWORD n = GetTempPathA(sizeof tmp, tmp);
    if (!n || n >= sizeof tmp) return 0;
    base = tmp;
    snprintf(g_dir, sizeof g_dir, "%sjpt_resource_tests_%lu", base, (unsigned long)GetCurrentProcessId());
#else
    base = getenv("TMPDIR");
    if (!base || !base[0]) base = "/tmp";
    snprintf(g_dir, sizeof g_dir, "%s/jpt_resource_tests_%ld", base, (long)getpid());
#endif
    /* Only an absolute folder this test names itself is ever written or emptied. */
    if (!strstr(g_dir, "jpt_resource_tests_") || strlen(g_dir) < 24) return 0;
    return jpt_fs_mkdir(g_dir);
}

static void test_path(const char* name, char* out, size_t cap) {
#ifdef _WIN32
    snprintf(out, cap, "%s\\%s", g_dir, name);
#else
    snprintf(out, cap, "%s/%s", g_dir, name);
#endif
}

static void write_bytes(const char* path, const void* data, size_t n) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(data, 1, n, f);
    fclose(f);
}

static size_t read_bytes(const char* path, void* data, size_t cap) {
    FILE* f = fopen(path, "rb");
    size_t n;
    if (!f) return 0;
    n = fread(data, 1, cap, f);
    fclose(f);
    return n;
}

static void test_blob_cache(void) {
    static unsigned char file[4096];
    const char a[] = "vertex shader bytes", b[] = "pixel shader bytes, longer";
    jpt_blob_t in[2] = { { a, sizeof a }, { b, sizeof b } }, out[2];
    char path[600], sub[600], tmp[620];
    void* storage = NULL;
    size_t n;
    if (!make_test_dir()) {
        CHECK(0, "temporary folder");
        return;
    }
    test_path("shaders.cache", path, sizeof path);
    CHECK(jpt_blob_cache_load(path, 7, 2, out, &storage) == JPT_BLOB_CACHE_MISSING, "a first session has no cache");
    CHECK(jpt_blob_cache_save(path, 7, in, 2), "saved");
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    CHECK(!jpt_fs_exists(tmp), "the temporary file is renamed over the cache");
    CHECK(jpt_blob_cache_load(path, 7, 2, out, &storage) == JPT_BLOB_CACHE_OK && out[0].size == sizeof a &&
              !memcmp(out[0].data, a, sizeof a) && out[1].size == sizeof b && !memcmp(out[1].data, b, sizeof b),
          "a warm cache returns the same blobs");
    free(storage);
    CHECK(jpt_blob_cache_load(path, 8, 2, out, &storage) == JPT_BLOB_CACHE_OTHER_FINGERPRINT && !storage,
          "another driver, device or shader set is rejected");
    CHECK(jpt_blob_cache_load(path, 7, 3, out, &storage) == JPT_BLOB_CACHE_BAD_HEADER, "another shader count is rejected");
    n = read_bytes(path, file, sizeof file);
    file[n - 12] ^= 0x01;
    write_bytes(path, file, n);
    CHECK(jpt_blob_cache_load(path, 7, 2, out, &storage) == JPT_BLOB_CACHE_DAMAGED, "a changed byte is rejected");
    write_bytes(path, file, n / 2);
    CHECK(jpt_blob_cache_load(path, 7, 2, out, &storage) != JPT_BLOB_CACHE_OK, "a truncated file is rejected");
    memcpy(file, "JPVK", 4);
    write_bytes(path, file, 64);
    CHECK(jpt_blob_cache_load(path, 7, 2, out, &storage) == JPT_BLOB_CACHE_BAD_HEADER, "an older cache format is rejected");
    {
        FILE* f = fopen(path, "wb");
        if (f) {
            fseek(f, (long)JPT_BLOB_CACHE_MAX_BYTES + 16, SEEK_SET);
            fputc(0, f);
            fclose(f);
        }
        CHECK(jpt_blob_cache_load(path, 7, 2, out, &storage) == JPT_BLOB_CACHE_TOO_LARGE, "an oversized file is rejected");
    }
    test_path("nested", sub, sizeof sub);
#ifdef _WIN32
    strcat(sub, "\\shaders.cache");
#else
    strcat(sub, "/shaders.cache");
#endif
    CHECK(jpt_blob_cache_save(sub, 7, in, 2), "the cache folder is created when missing");
    CHECK(!jpt_blob_cache_save(sub, 7, in, 0), "nothing to save is refused");
    jpt_fs_remove(sub);
    test_path("nested", sub, sizeof sub);
    jpt_fs_remove_dir(sub);
    jpt_fs_remove(path);
    jpt_fs_remove_dir(g_dir);
}

/* ---- threaded metrics ---- */

static void test_threaded_guest_time(void) {
    fm_summary_t s;
    double now = 0.0;
    fm_reset();
    fm_set_render_thread(1);
    fm_frame_presented(now, 1);
    for (int i = 0; i < 200; i++) {
        fm_note_present(12.0);
        fm_note_producer_wait(2.0);
        now += 17.0;
        fm_frame_presented(now, 1);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.cpu_ms > 14.99 && s.cpu_ms < 15.01, "Present beside the guest thread is not taken from its time (%.2f)",
          s.cpu_ms);
    CHECK(s.present_ms > 11.99 && s.present_ms < 12.01 && s.producer_wait_ms > 1.99, "Present and the slot wait stay "
          "reported apart");
    fm_reset();
    fm_set_render_thread(0);
    fm_frame_presented(0.0, 1);
    fm_note_present(12.0);
    fm_frame_presented(17.0, 1);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.cpu_ms > 4.99 && s.cpu_ms < 5.01, "without a render thread Present is the guest's own wait (%.2f)", s.cpu_ms);
}

static void test_resources_line(void) {
    fm_summary_t s;
    char line[1600];
    fm_reset();
    fm_frame_presented(0.0, 0);
    fm_time(FM_T_TEX_PREP_GUEST, 0.4);
    fm_count(FM_COPY_HISTORY_BYTES, 1048576u * 14u);
    fm_count(FM_REC_GEOMETRY_BYTES, 1048576u / 2u);
    fm_count(FM_REC_FRAMES, 1);
    fm_count(FM_TEXTURE_BANDED_UPLOADS, 2);
    fm_frame_presented(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_resources(&s, 3, line, sizeof line) == 1, "a frame with resource work has a resources line");
    CHECK(strstr(line, "texture preparation 0.400 ms") && strstr(line, "3 worker threads") &&
              strstr(line, "history 14.00 MB") && strstr(line, "geometry 0.500 MB") && !strstr(line, "jobs") &&
              strstr(line, "2.00 textures in row bands on the workers"),
          "resources line: %s", line);
    fm_reset();
    fm_frame_presented(0.0, 0);
    fm_count(FM_COPY_WATER_BYTES, 1048576u);
    fm_frame_presented(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_resources(&s, 0, line, sizeof line) == 1 && strstr(line, "recorded upload data: n/a"),
          "a renderer that records no command lists reports the recorded bytes as unavailable, not zero: %s", line);
    fm_reset();
    fm_frame_presented(0.0, 0);
    fm_frame_presented(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_resources(&s, 3, line, sizeof line) == 0, "no resources line without resource work");
}

static volatile long g_rq_gate;

static int blocking_execute(void* user, jpt_rq_item_t* item) {
    (void)user;
    (void)item;
    while (!atomic_get(&g_rq_gate)) sleep_ms(1);
    return JPT_RQ_OK;
}

/* Log 448 reported high 3 in the exit line and high 2 per frame: one counts every packet when submitted, the other the
 * packets pending right after a frame's submission. */
static void test_queue_high_water_kinds(void) {
    jpt_rq_config_t cfg;
    jpt_render_queue_t* q;
    jpt_rq_stats_t st;
    unsigned after_frame[2];
    int payload = 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.max_frames = 2;
    cfg.threaded = 1;
    cfg.execute = blocking_execute;
    atomic_set(&g_rq_gate, 0);
    q = jpt_rq_create(&cfg);
    if (!q || !jpt_rq_threaded(q)) {
        CHECK(0, "render queue thread");
        jpt_rq_destroy(q);
        return;
    }
    jpt_rq_submit(q, &payload, sizeof payload, 1);
    after_frame[0] = jpt_rq_pending(q);
    jpt_rq_submit(q, &payload, sizeof payload, 1);
    after_frame[1] = jpt_rq_pending(q);
    jpt_rq_submit(q, &payload, sizeof payload, 0);
    jpt_rq_get_stats(q, &st);
    CHECK(st.depth_high_water == 3 && st.frames_high_water == 2,
          "every packet counts at submission (high %u), frames stay within the frame queue (%u)", st.depth_high_water,
          st.frames_high_water);
    CHECK(after_frame[0] <= 2 && after_frame[1] <= 2, "pending after each frame's submission: %u, %u", after_frame[0],
          after_frame[1]);
    atomic_set(&g_rq_gate, 1);
    jpt_rq_drain(q, JPT_RQ_BARRIER_SHUTDOWN);
    jpt_rq_destroy(q);
}

static double now_us(void) {
#ifdef _WIN32
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1e6 / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec * 1e-3;
#endif
}

static int ascending(const void* a, const void* b) {
    const double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

/* How long handing a job to an idle worker takes: the floor a parallel split of per-frame work has to beat. */
static void report_dispatch_latency(void) {
    enum { SAMPLES = 200 };
    jpt_wp_config_t cfg = { 2, 0 };
    jpt_worker_pool_t* p = jpt_wp_create(&cfg);
    static double us[SAMPLES];
    volatile long done = 0;
    int taken = 0;
    CHECK(p != NULL, "latency pool starts");
    if (!p) return;
    for (int i = 0; i < SAMPLES; i++) {
        sleep_ms(2);
        const double t0 = now_us();
        jpt_wp_job_t* job = jpt_wp_submit(p, 0, count_job, (void*)&done);
        if (!job) continue;
        while (!jpt_wp_finished(p, job) && now_us() - t0 < 1e6) {}
        us[taken++] = now_us() - t0;
        jpt_wp_wait(p, job);
        jpt_wp_release(p, job);
    }
    jpt_wp_destroy(p);
    CHECK(taken == SAMPLES, "every latency job was taken");
    if (!taken) return;
    qsort(us, (size_t)taken, sizeof us[0], ascending);
    printf("worker dispatch, submit to finished with idle workers: median %.1f us, 90th percentile %.1f us\n",
           us[taken / 2], us[taken * 9 / 10]);
}

int main(void) {
    test_pool_lifecycle();
    test_pool_run_and_wait();
    test_pool_dedup_bounds_cancel();
    CHECK(rw_start(2) == 1 && rw_threads() == 2, "resource workers start");
    rw_stop();
    CHECK(rw_pool() == NULL && rw_threads() == 0, "resource workers stop");
    test_blob_cache();
    test_threaded_guest_time();
    test_resources_line();
    test_queue_high_water_kinds();
    report_dispatch_latency();
    printf("resource_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
