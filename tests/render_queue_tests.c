/*
 * The render queue, frame pacing and the render thread metrics (headless, the same source runs on Linux): ordering,
 * immutable payloads, the frame limit and its backpressure, slot wraparound, shutdown with work pending, a failing
 * render thread, the synchronous queue, barriers by reason, the frame rate limit and the overlay and log lines.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#include "frame_metrics.h"
#include "frame_pacing.h"
#include "jpt_frame_pacer.h"
#include "jpt_render_queue.h"
#include "render_queue_metrics.h"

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

/* ---- a recording backend ---- */

#define LOG_MAX 65536u

typedef struct {
    uint32_t value;
    uint32_t check; /* value * 2654435761: a torn or reused payload fails it */
    int fatal;
    int sleep_ms;
} cmd_t;

static struct {
    volatile int gate_closed;
    volatile long executing;
    uint32_t executed[LOG_MAX];
    unsigned executed_n;
    uint32_t completed[LOG_MAX];
    uint64_t completed_serial[LOG_MAX];
    unsigned completed_n, corrupt, inline_runs;
} B;

static void backend_reset(void) { memset(&B, 0, sizeof B); }

static int execute(void* user, jpt_rq_item_t* item) {
    const cmd_t* c = (const cmd_t*)item->payload;
    (void)user;
    while (B.gate_closed) sleep_ms(1);
    if (item->size != sizeof *c || c->check != c->value * 2654435761u) B.corrupt++;
    if (c->sleep_ms) sleep_ms(c->sleep_ms);
    if (B.executed_n < LOG_MAX) B.executed[B.executed_n++] = c->value;
    if (item->ran_inline) B.inline_runs++;
    item->present_ms = 0.5;
    return c->fatal ? JPT_RQ_FATAL : JPT_RQ_OK;
}

static void complete(void* user, const jpt_rq_item_t* item) {
    const cmd_t* c = (const cmd_t*)item->payload;
    (void)user;
    if (B.completed_n < LOG_MAX) {
        B.completed[B.completed_n] = c->value;
        B.completed_serial[B.completed_n++] = item->serial;
    }
}

static jpt_render_queue_t* make_queue(int threaded, unsigned frames) {
    jpt_rq_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.threaded = threaded;
    cfg.max_frames = frames;
    cfg.execute = execute;
    cfg.complete = complete;
    return jpt_rq_create(&cfg);
}

static uint64_t submit(jpt_render_queue_t* q, uint32_t value, int frame) {
    cmd_t c;
    memset(&c, 0, sizeof c);
    c.value = value;
    c.check = value * 2654435761u;
    return jpt_rq_submit(q, &c, sizeof c, frame);
}

static int in_order(const uint32_t* log, unsigned n, uint32_t first) {
    for (unsigned i = 0; i < n; i++)
        if (log[i] != first + i) return 0;
    return 1;
}

/* ---- a helper thread that opens the gate later ---- */

static int g_open_after_ms;

#ifdef _WIN32
static DWORD WINAPI opener(LPVOID arg) {
    (void)arg;
    sleep_ms(g_open_after_ms);
    B.gate_closed = 0;
    return 0;
}
static void open_gate_later(int ms) {
    HANDLE h;
    g_open_after_ms = ms;
    h = CreateThread(NULL, 0, opener, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
#else
static void* opener(void* arg) {
    (void)arg;
    sleep_ms(g_open_after_ms);
    B.gate_closed = 0;
    return NULL;
}
static void open_gate_later(int ms) {
    pthread_t t;
    g_open_after_ms = ms;
    if (pthread_create(&t, NULL, opener, NULL) == 0) pthread_detach(t);
}
#endif

/* ---- tests ---- */

static void test_order_and_immutable_payloads(void) {
    jpt_render_queue_t* q;
    cmd_t c;
    backend_reset();
    q = make_queue(1, 2);
    CHECK(q && jpt_rq_threaded(q), "the render thread starts");
    memset(&c, 0, sizeof c);
    for (uint32_t i = 0; i < 500; i++) {
        c.value = i;
        c.check = i * 2654435761u;
        jpt_rq_submit(q, &c, sizeof c, 0);
        c.value = 0xDEADBEEFu; /* the caller's copy changes at once: the queued one must not */
        c.check = 0;
    }
    jpt_rq_drain(q, JPT_RQ_BARRIER_READBACK);
    CHECK(B.executed_n == 500 && in_order(B.executed, B.executed_n, 0), "executed in submission order (%u)", B.executed_n);
    CHECK(B.completed_n == 500 && in_order(B.completed, B.completed_n, 0), "completions in the same order (%u)", B.completed_n);
    CHECK(B.corrupt == 0, "every payload is the value it was submitted with (%u torn)", B.corrupt);
    CHECK(B.completed_serial[0] == 1 && B.completed_serial[499] == 500, "serials count from 1");
    CHECK(jpt_rq_pending(q) == 0 && jpt_rq_executed_serial(q) == 500, "drained: nothing pending");
    {
        unsigned char big[JPT_RQ_PAYLOAD_MAX + 1];
        memset(big, 0, sizeof big);
        CHECK(jpt_rq_submit(q, big, sizeof big, 0) == 0, "a payload larger than a slot is refused, never truncated");
    }
    jpt_rq_destroy(q);
    jpt_rq_destroy(NULL);
}

static void test_frame_backpressure(void) {
    for (unsigned frames = 1; frames <= 2; frames++) {
        jpt_render_queue_t* q;
        jpt_rq_stats_t s;
        int64_t start;
        double waited;
        backend_reset();
        q = make_queue(1, frames);
        B.gate_closed = 1;
        for (unsigned i = 0; i < frames; i++) submit(q, i, 1); /* the first is held at the gate, the rest wait behind it */
        sleep_ms(20);
        CHECK(B.executed_n == 0, "queue %u: the render thread is held", frames);
        open_gate_later(60);
        start = jpt_rq_now_ns();
        submit(q, frames, 1);
        waited = (double)(jpt_rq_now_ns() - start) / 1e6;
        CHECK(waited >= 30.0, "queue %u: a frame beyond the limit waits for the render thread (%.1f ms)", frames, waited);
        jpt_rq_drain(q, JPT_RQ_BARRIER_SHUTDOWN);
        jpt_rq_get_stats(q, &s);
        CHECK(s.producer_wait_ms >= 30.0, "queue %u: the wait is counted as producer wait (%.1f ms)", frames, s.producer_wait_ms);
        CHECK(s.frames_high_water == frames && s.depth_high_water <= frames, "queue %u: never more than the limit pending (%u)",
              frames, s.frames_high_water);
        CHECK(s.frames == frames + 1u && s.frames_async == frames + 1u && s.frames_sync == 0, "queue %u: frames counted", frames);
        CHECK(in_order(B.executed, B.executed_n, 0) && B.executed_n == frames + 1u, "queue %u: in order", frames);
        jpt_rq_destroy(q);
    }
    {
        /* Packets that end no frame do not count against the frame limit, only against the slots. */
        jpt_render_queue_t* q;
        backend_reset();
        q = make_queue(1, 1);
        B.gate_closed = 1;
        submit(q, 0, 1);
        for (uint32_t i = 1; i < JPT_RQ_SLOTS; i++) submit(q, i, 0);
        CHECK(jpt_rq_pending(q) == JPT_RQ_SLOTS, "every slot taken while the render thread is held");
        open_gate_later(30);
        submit(q, JPT_RQ_SLOTS, 0);
        jpt_rq_drain(q, JPT_RQ_BARRIER_SHUTDOWN);
        CHECK(B.executed_n == JPT_RQ_SLOTS + 1u && in_order(B.executed, B.executed_n, 0), "a full ring waits, then wraps");
        jpt_rq_destroy(q);
    }
}

static void test_wraparound_and_stress(void) {
    unsigned rounds = 0, ok = 0;
    for (unsigned round = 0; round < 20; round++) {
        jpt_render_queue_t* q;
        const unsigned n = 4000;
        backend_reset();
        q = make_queue(1, 1u + round % 2u);
        for (uint32_t i = 0; i < n; i++) {
            submit(q, i, (i % 7u) == 0u);
            if ((i % 97u) == 0u) jpt_rq_poll(q);
            if ((i % 1013u) == 0u) jpt_rq_wait_executed(q, jpt_rq_last_serial(q));
        }
        jpt_rq_destroy(q);
        rounds++;
        if (B.executed_n == n && B.completed_n == n && in_order(B.executed, n, 0) && in_order(B.completed, n, 0) && !B.corrupt)
            ok++;
    }
    CHECK(ok == rounds, "20 rounds of 4000 packets through %u slots: every packet once, in order, intact (%u of %u)",
          JPT_RQ_SLOTS, ok, rounds);
}

static void test_shutdown_with_work_pending(void) {
    jpt_render_queue_t* q;
    backend_reset();
    q = make_queue(1, 2);
    B.gate_closed = 1;
    for (uint32_t i = 0; i < 5; i++) submit(q, i, i == 4);
    open_gate_later(20);
    jpt_rq_destroy(q);
    CHECK(B.executed_n == 5 && B.completed_n == 5, "destroy executes and delivers what was pending (%u, %u)", B.executed_n,
          B.completed_n);
}

static void test_worker_failure_falls_back(void) {
    jpt_render_queue_t* q;
    jpt_rq_stats_t s;
    cmd_t c;
    backend_reset();
    q = make_queue(1, 2);
    for (uint32_t i = 0; i < 20; i++) {
        memset(&c, 0, sizeof c);
        c.value = i;
        c.check = i * 2654435761u;
        c.fatal = i == 5;
        jpt_rq_submit(q, &c, sizeof c, 1);
    }
    jpt_rq_drain(q, JPT_RQ_BARRIER_DEVICE);
    jpt_rq_get_stats(q, &s);
    CHECK(B.executed_n == 20 && in_order(B.executed, 20, 0), "nothing is lost after the render thread fails (%u)", B.executed_n);
    CHECK(!jpt_rq_threaded(q) && jpt_rq_fallback(q) == JPT_RQ_FALLBACK_WORKER_FAILED, "the queue says why it is synchronous");
    CHECK(s.failures >= 1 && s.frames_sync > 0 && B.inline_runs == s.inline_packets, "the rest ran on the producer thread (%llu)",
          s.frames_sync);
    submit(q, 20, 1);
    CHECK(B.executed_n == 21 && B.completed_n == 21, "and later packets run at submit");
    jpt_rq_destroy(q);
    CHECK(!strcmp(jpt_rq_fallback_name(JPT_RQ_FALLBACK_WORKER_FAILED), "render thread failed"), "named reason");
}

static void test_synchronous_queue(void) {
    jpt_render_queue_t* q;
    jpt_rq_stats_t s;
    backend_reset();
    q = make_queue(0, 2);
    CHECK(q && !jpt_rq_threaded(q) && jpt_rq_fallback(q) == JPT_RQ_FALLBACK_DISABLED, "threaded off: a synchronous queue");
    submit(q, 0, 1);
    CHECK(B.executed_n == 1 && B.completed_n == 1, "executed and delivered at submit");
    submit(q, 1, 0);
    jpt_rq_get_stats(q, &s);
    CHECK(s.frames_sync == 1 && s.frames_async == 0 && s.inline_packets == 2, "counted as synchronous");
    jpt_rq_destroy(q);
}

static void test_barriers(void) {
    jpt_render_queue_t* q;
    jpt_rq_stats_t s;
    uint64_t serial;
    backend_reset();
    q = make_queue(1, 1);
    B.gate_closed = 1;
    serial = submit(q, 0, 1);
    open_gate_later(20);
    jpt_rq_wait_executed(q, serial);
    CHECK(jpt_rq_executed_serial(q) >= serial && B.executed_n == 1, "a wait for one packet returns once it has executed");
    jpt_rq_drain(q, JPT_RQ_BARRIER_READBACK);
    jpt_rq_drain(q, JPT_RQ_BARRIER_READBACK);
    jpt_rq_drain(q, JPT_RQ_BARRIER_RESIZE);
    jpt_rq_get_stats(q, &s);
    CHECK(s.barriers[JPT_RQ_BARRIER_READBACK] == 2 && s.barriers[JPT_RQ_BARRIER_RESIZE] == 1, "barriers counted by reason");
    CHECK(!strcmp(jpt_rq_barrier_name(JPT_RQ_BARRIER_READBACK), "readback") &&
              !strcmp(jpt_rq_barrier_name(JPT_RQ_BARRIER_SHUTDOWN), "shutdown"),
          "barrier names");
    jpt_rq_destroy(q);
}

static void test_fps_policy(void) {
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_UNLIMITED, 0, 60.0) == 0.0, "Unlimited: no limit");
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_144, 0, 60.0) == 144.0, "VSync off: the limit itself");
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_60, 1, 60.0) == 0.0 && jpt_fps_target(JPT_FPS_LIMIT_144, 1, 60.0) == 0.0,
          "VSync on: a limit at or above the refresh rate is VSync's own (no second wait)");
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_60, 1, 59.94) == 0.0, "59.94 Hz with 60: VSync's own");
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_30, 1, 60.0) == 30.0, "VSync on: a lower limit still holds");
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_MONITOR, 0, 165.0) == 165.0 && jpt_fps_target(JPT_FPS_LIMIT_MONITOR, 1, 165.0) == 0.0,
          "Match monitor: the refresh rate, nothing more with VSync");
    CHECK(jpt_fps_target(JPT_FPS_LIMIT_MONITOR, 0, 0.0) == 0.0, "Match monitor with an unknown rate: no limit");
    CHECK(jpt_fps_target(-1, 0, 60.0) == 0.0 && jpt_fps_target(JPT_FPS_LIMIT_COUNT, 0, 60.0) == 0.0, "out of range: none");
    CHECK(!strcmp(jpt_fps_limit_keys[JPT_FPS_LIMIT_MONITOR], "monitor") && jpt_fps_limit_rates[JPT_FPS_LIMIT_240] == 240, "keys");
    CHECK(jpt_frame_queue_depth(0, 2, 0) == 0 && jpt_frame_queue_depth(1, 1, 0) == 1 && jpt_frame_queue_depth(1, 2, 0) == 2,
          "frame queue: off, 1, 2");
    CHECK(jpt_frame_queue_depth(1, 2, 1) == 1 && jpt_frame_queue_depth(1, 7, 0) == 2, "Low latency keeps 1; at most 2");
    CHECK(jpt_present_completed(0) && jpt_present_completed((long)0x087A0001) && !jpt_present_completed((long)0x887A0005) &&
              !jpt_present_completed((long)0x887A0001) && !jpt_present_completed((long)0x087A0002),
          "S_OK and occluded count as presented; a removed device and the other statuses do not");
    CHECK(jpt_present_may_tear(0, 1) && !jpt_present_may_tear(1, 1) && !jpt_present_may_tear(0, 0) && !jpt_present_may_tear(2, 1),
          "a Present tears only without VSync on a tearing-capable chain");
}

static void test_pacer_schedule(void) {
    jpt_pacer_t p;
    const int64_t ms = 1000000;
    int64_t now = 0, wait;
    memset(&p, 0, sizeof p);
    jpt_pacer_set_rate(&p, 0.0);
    CHECK(jpt_pacer_next(&p, 0) == 0, "no rate: never waits");
    jpt_pacer_set_rate(&p, 100.0);
    CHECK(jpt_pacer_next(&p, now) == 0, "the first frame starts at once");
    for (int i = 0; i < 100; i++) {
        now += 2 * ms; /* a 2 ms frame */
        wait = jpt_pacer_next(&p, now);
        now += wait;
    }
    CHECK(llabs(now - 1000 * ms) <= ms, "100 fast frames at 100 FPS take one second (%lld ms)", (long long)(now / ms));
    now += 50 * ms; /* a stall */
    CHECK(jpt_pacer_next(&p, now) == 0, "a late frame starts at once");
    now += 1 * ms;
    wait = jpt_pacer_next(&p, now);
    CHECK(wait >= 8 * ms && wait <= 9 * ms, "and the next keeps a whole interval instead of a burst (%lld us)", (long long)(wait / 1000));
    now += wait + 12 * ms; /* a frame slightly longer than the interval: the average holds */
    wait = jpt_pacer_next(&p, now);
    CHECK(wait == 0, "slightly late: no wait");
    now += 1 * ms;
    wait = jpt_pacer_next(&p, now);
    CHECK(wait > 0 && wait < 10 * ms, "then back on the schedule (%lld us)", (long long)(wait / 1000));
    jpt_pacer_set_rate(&p, 144.0);
    CHECK(jpt_pacer_next(&p, now) == 0 && p.interval_ns == 6944444, "a new rate restarts the schedule");
    {
        int64_t t0 = jpt_rq_now_ns();
        jpt_pacer_sleep_ns(3 * ms);
        CHECK(jpt_rq_now_ns() - t0 >= 2 * ms, "the sleep waits about as asked");
        jpt_pacer_sleep_ns(-5);
    }
}

static int g_latency_waits;
static void latency_wait(void) {
    g_latency_waits++;
    sleep_ms(2);
}

static void test_frame_pacing_metrics(void) {
    fm_summary_t s;
    char line[1400];
    double now = 0.0;
    fm_reset();
    frame_pacing_configure(JPT_FPS_LIMIT_UNLIMITED, 0);
    for (int i = 0; i < 20; i++) {
        frame_pacing_end_frame(NULL);
        fm_note_present(1.0);
        fm_frame_presented(now += 10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.pacing_ms == 0.0 && !fm_format_threading(&s, line, sizeof line), "nothing to pace: no pacing line, as before");
    CHECK(fabs(s.cpu_ms - 9.0) < 1e-6, "CPU is the interval minus the present wait (%.3f)", s.cpu_ms);
    frame_pacing_end_frame(latency_wait);
    fm_frame_presented(now += 10.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(g_latency_waits == 1 && s.pacing_ms > 0.0, "a latency wait is pacing time (%.3f)", s.pacing_ms);
    CHECK(fm_format_threading(&s, line, sizeof line) && strstr(line, "pacing wait"), "and gets its line (%s)", line);
    frame_pacing_configure(JPT_FPS_LIMIT_240, 0);
    CHECK(fabs(frame_pacing_target_fps() - 240.0) < 1e-9, "240 FPS");
    {
        int64_t t0 = jpt_rq_now_ns();
        for (int i = 0; i < 25; i++) frame_pacing_end_frame(NULL);
        CHECK((jpt_rq_now_ns() - t0) / 1000000 >= 90, "25 frames at 240 FPS take about 100 ms (%lld ms)",
              (long long)((jpt_rq_now_ns() - t0) / 1000000));
    }
    frame_pacing_configure(JPT_FPS_LIMIT_60, 1);
    CHECK(frame_pacing_target_fps() == 0.0 || frame_pacing_target_fps() == 60.0, "60 with VSync and no known monitor rate");
}

static void test_render_thread_metrics(void) {
    jpt_rq_stats_t prev, now;
    fm_summary_t s;
    char line[1400], text[512];
    double t = 0.0;
    int lines = 1;
    fm_reset();
    memset(&prev, 0, sizeof prev);
    memset(&now, 0, sizeof now);
    fm_set_render_thread(1);
    fm_frame_presented(t, 0);
    for (int i = 0; i < 100; i++) {
        now.packets += 2;
        now.frames++;
        now.frames_async++;
        now.barriers[JPT_RQ_BARRIER_READBACK] += i % 10 == 0;
        now.payload_bytes += 96;
        now.producer_wait_ms += 4.0;
        now.exec_ms += 3.0;
        now.consumer_wait_ms += 12.0;
        rq_metrics_feed(&now, &prev);
        fm_note_queue_depth(1);
        fm_note_present(2.5); /* the render thread's Present */
        fm_frame_rendered();
        fm_frame_presented(t += 16.0, 0);
    }
    fm_set_render_thread(0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.threaded_frames == 100 && fabs(s.producer_wait_ms - 4.0) < 1e-9, "every frame with the render thread, 4 ms slot wait");
    CHECK(fabs(s.cpu_ms - 12.0) < 1e-9, "guest thread time is the interval minus the slot wait, not minus Present (%.3f)", s.cpu_ms);
    CHECK(fabs(s.present_ms - 2.5) < 1e-9, "present wait is still the Present call's time (%.3f)", s.present_ms);
    CHECK(fabs(s.per_frame[FM_RT_PACKETS] - 2.0) < 1e-9 && fabs(s.per_frame[FM_RT_FRAMES_ASYNC] - 1.0) < 1e-9 &&
              fabs(s.per_frame[FM_RT_BARRIERS] - 0.1) < 1e-9,
          "packets, frames and barriers per frame");
    CHECK(fabs(s.timer_ms[FM_T_RENDER_EXEC] - 3.0) < 1e-9 && fabs(s.timer_ms[FM_T_CONSUMER_WAIT] - 12.0) < 1e-9,
          "render thread busy and idle time per frame");
    CHECK(s.queue_high_water == 1 && fabs(s.per_frame[FM_RT_QUEUE_DEPTH] - 1.0) < 1e-9, "queue depth");
    CHECK(fm_format_threading(&s, line, sizeof line) && strstr(line, "render thread 100% of frames") && strstr(line, "queue slot wait 4.00 ms"),
          "the render thread line (%s)", line);
    fm_format_timing(&s, "session", line, sizeof line);
    CHECK(strstr(line, "present wait 2.50 ms") && strstr(line, "CPU 12.00 ms"), "the timing line keeps its shape (%s)", line);
    fm_frame_presented(t += 1000.0, 0);
    fm_summary(FM_SCOPE_OVERLAY, &s);
    if (s.frames) {
        fm_format_overlay(&s, text, sizeof text);
        for (const char* p = text; *p; p++) lines += *p == '\n';
        CHECK(lines == 9 && strstr(text, "slot wait"), "the overlay adds one line with a render thread (%d)", lines);
    }
}

int main(void) {
    test_order_and_immutable_payloads();
    test_frame_backpressure();
    test_wraparound_and_stress();
    test_shutdown_with_work_pending();
    test_worker_failure_falls_back();
    test_synchronous_queue();
    test_barriers();
    test_fps_policy();
    test_pacer_schedule();
    test_frame_pacing_metrics();
    test_render_thread_metrics();
    printf("render_queue_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
