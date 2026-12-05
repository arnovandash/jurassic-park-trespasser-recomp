/* The machine lock hand-over sleeps 100 us (linux_spine.c). On Windows that sleep is compat/win64/posix_win.c: it must stay a
 * high-resolution wait, not Sleep() rounded up to the scheduler tick. */
#include <windows.h>

#include <stdio.h>
#include <time.h>

#include "jpt_render_queue.h"

#define ROUNDS 200

static double average_ms(long nanoseconds, double* worst) {
    const struct timespec pause = { 0, nanoseconds };
    const int64_t start = jpt_rq_now_ns();
    int64_t previous = start;
    *worst = 0.0;
    for (int i = 0; i < ROUNDS; i++) {
        nanosleep(&pause, NULL);
        const int64_t now = jpt_rq_now_ns();
        if ((double)(now - previous) / 1e6 > *worst) *worst = (double)(now - previous) / 1e6;
        previous = now;
    }
    return (double)(previous - start) / 1e6 / ROUNDS;
}

int main(void) {
    double worst = 0.0;
    int64_t start = jpt_rq_now_ns();
    for (int i = 0; i < 20; i++) Sleep(1);
    printf("Sleep(1): %.3f ms on average\n", (double)(jpt_rq_now_ns() - start) / 1e6 / 20.0);
    const double short_wait = average_ms(100000, &worst);
    printf("nanosleep(100 us): %.3f ms on average, %.3f ms worst of %d\n", short_wait, worst, ROUNDS);
    const int passed = short_wait >= 0.1 && short_wait < 4.0;
    printf("win64_timing_tests: %d checks, %d failures\n", 1, passed ? 0 : 1);
    return passed ? 0 : 1;
}
