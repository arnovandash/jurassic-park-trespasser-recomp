/* Frame-rate limit and frame-queue policy, shared by both hosts and every renderer. The limit holds the start of each
 * frame to a deadline on a monotonic clock; it never changes how the game measures time, only how often a frame starts. */
#ifndef JPT_FRAME_PACER_H
#define JPT_FRAME_PACER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    JPT_FPS_LIMIT_UNLIMITED,
    JPT_FPS_LIMIT_30,
    JPT_FPS_LIMIT_60,
    JPT_FPS_LIMIT_90,
    JPT_FPS_LIMIT_120,
    JPT_FPS_LIMIT_144,
    JPT_FPS_LIMIT_165,
    JPT_FPS_LIMIT_240,
    JPT_FPS_LIMIT_MONITOR,
    JPT_FPS_LIMIT_COUNT
};
extern const char* const jpt_fps_limit_keys[JPT_FPS_LIMIT_COUNT];
/* Frames per second; 0 for Unlimited, -1 for Match Monitor. */
extern const int jpt_fps_limit_rates[JPT_FPS_LIMIT_COUNT];

/* The rate the limiter holds, 0 for none. Match Monitor follows refresh_hz (none when unknown). With VSync on, a limit at
 * or above the refresh rate is what VSync already does, so it adds no wait of its own. */
double jpt_fps_target(int limit, int vsync, double refresh_hz);

/* Whether a Present may tear: only without VSync, and only on a swap chain made tearing-capable. A windowed flip-model
 * chain that is not lets the compositor hold every Present to the monitor's refresh, VSync off or not. */
int jpt_present_may_tear(int sync_interval, int chain_allows_tearing);

/* Whether a Present's result means the frame went out: S_OK, or DXGI_STATUS_OCCLUDED (a covered window is a success that
 * shows nothing, and its frame is still counted and paced). */
int jpt_present_completed(long hr);

/* Frames the guest may have submitted and not yet executed by the render thread: the Frame queue setting, 1 with Low
 * latency mode, 0 when rendering is not threaded. */
unsigned jpt_frame_queue_depth(int threaded, unsigned frame_queue, int low_latency);

typedef struct {
    int64_t interval_ns, deadline_ns;
    int scheduled;
} jpt_pacer_t;

void jpt_pacer_set_rate(jpt_pacer_t* p, double fps);
/* At the end of a frame: how long to wait before the next one starts (0: start now). A frame later than a whole
 * interval restarts the schedule rather than letting the next frames catch up in a burst. */
int64_t jpt_pacer_next(jpt_pacer_t* p, int64_t now_ns);
/* Sleeps on a high-resolution timer; never spins. */
void jpt_pacer_sleep_ns(int64_t ns);

#ifdef __cplusplus
}
#endif

#endif
