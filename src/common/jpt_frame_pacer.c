#include "jpt_frame_pacer.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#else
#include <errno.h>
#include <time.h>
#endif

const char* const jpt_fps_limit_keys[JPT_FPS_LIMIT_COUNT] = { "unlimited", "30",  "60",  "90",     "120",
                                                              "144",       "165", "240", "monitor" };
const int jpt_fps_limit_rates[JPT_FPS_LIMIT_COUNT] = { 0, 30, 60, 90, 120, 144, 165, 240, -1 };

double jpt_fps_target(int limit, int vsync, double refresh_hz) {
    double fps;
    if (limit < 0 || limit >= JPT_FPS_LIMIT_COUNT) return 0.0;
    fps = jpt_fps_limit_rates[limit];
    if (fps < 0.0) fps = refresh_hz > 0.0 ? refresh_hz : 0.0;
    if (fps <= 0.0) return 0.0;
    /* Half a hertz of slack: a 59.94 Hz monitor with a limit of 60 is still VSync's own rate. */
    if (vsync && refresh_hz > 0.0 && fps >= refresh_hz - 0.5) return 0.0;
    return fps;
}

int jpt_present_may_tear(int sync_interval, int chain_allows_tearing) { return sync_interval == 0 && chain_allows_tearing != 0; }

int jpt_present_completed(long hr) { return hr == 0L || (unsigned long)hr == 0x087A0001ul; }

unsigned jpt_frame_queue_depth(int threaded, unsigned frame_queue, int low_latency) {
    if (!threaded) return 0u;
    if (low_latency || frame_queue < 2u) return 1u;
    return 2u;
}

void jpt_pacer_set_rate(jpt_pacer_t* p, double fps) {
    int64_t interval = fps > 0.0 ? (int64_t)(1e9 / fps + 0.5) : 0;
    if (interval != p->interval_ns) p->scheduled = 0;
    p->interval_ns = interval;
}

int64_t jpt_pacer_next(jpt_pacer_t* p, int64_t now_ns) {
    int64_t wait;
    if (p->interval_ns <= 0) {
        p->scheduled = 0;
        return 0;
    }
    if (!p->scheduled) {
        p->scheduled = 1;
        p->deadline_ns = now_ns + p->interval_ns;
        return 0;
    }
    if (now_ns >= p->deadline_ns) {
        p->deadline_ns += p->interval_ns;
        if (p->deadline_ns <= now_ns) p->deadline_ns = now_ns + p->interval_ns;
        return 0;
    }
    wait = p->deadline_ns - now_ns;
    p->deadline_ns += p->interval_ns;
    return wait;
}

void jpt_pacer_sleep_ns(int64_t ns) {
    if (ns <= 0) return;
#ifdef _WIN32
    {
        static HANDLE timer;
        static int tried;
        LARGE_INTEGER due;
        if (!tried) {
            tried = 1;
            timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
        }
        due.QuadPart = -(LONGLONG)((ns + 99) / 100);
        if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
        else Sleep((DWORD)((ns + 999999) / 1000000));
    }
#else
    {
        struct timespec ts;
        ts.tv_sec = (time_t)(ns / 1000000000LL);
        ts.tv_nsec = (long)(ns % 1000000000LL);
#ifdef __APPLE__
        /* macOS has no clock_nanosleep; a relative nanosleep is the same wait. */
        while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
        }
#else
        while (clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, &ts) == EINTR) {
        }
#endif
    }
#endif
}
