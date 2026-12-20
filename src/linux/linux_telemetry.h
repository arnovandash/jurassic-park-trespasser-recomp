/* The short performance summary of the normal log, for judging a run on a computer nobody here has: the machine and the
 * settings once at the first frame, and what the gameplay reached every five minutes and at exit. Log file only. */
#ifndef LINUX_TELEMETRY_H
#define LINUX_TELEMETRY_H

#include <stddef.h>
#include <stdint.h>

#include "frame_metrics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *renderer, *card, *processor, *ambient_occlusion, *world_detail, *fps_limit;
    unsigned threads, msaa;
    uint64_t ram_total, video_memory; /* 0: unknown */
    int width, height, vsync;
} lx_machine_t;

typedef enum { LX_LIMIT_PROCESSOR, LX_LIMIT_CARD, LX_LIMIT_PACING } lx_limit_t;

/* What kept the frame rate where it was. paced: VSync or an FPS limit was on. */
lx_limit_t lx_telemetry_limit(const fm_summary_t* s, int paced);
void lx_telemetry_format_machine(const lx_machine_t* m, char* out, size_t cap);
/* 0 without gameplay frames. */
int lx_telemetry_format_result(const fm_summary_t* s, const fm_pacing_t* p, int paced, char* out, size_t cap);

/* Once a presented frame, after fm_frame_presented; width x height is the picture without a GPU renderer. */
void lx_telemetry_frame(double now_ms, int width, int height);
void lx_telemetry_log_summary(void);
void lx_telemetry_reset(void);

#ifdef __cplusplus
}
#endif

#endif
