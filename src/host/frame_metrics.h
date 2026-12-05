#ifndef JPT_FRAME_METRICS_H
#define JPT_FRAME_METRICS_H

/* Frame pacing and per-frame renderer work, shared by every backend and both hosts. Guest thread only; no device
 * calls, so tests run it headless. */

#include <stddef.h>
#include <stdint.h>

typedef enum {
    FM_DRAW_CALLS,          /* guest DrawPrimitive calls */
    FM_BATCHES,             /* draws submitted to the GPU API */
    FM_STATE_CHANGES,       /* render, stage and viewport states that changed value */
    FM_STATE_REDUNDANT,     /* states set to the value they already had */
    FM_STATE_BREAKS,        /* batches ended by a state change */
    FM_STATE_BREAKS_SAME,   /* of them, the next batch had exactly the same GPU state */
    FM_TEXTURE_BINDS,
    FM_SAMPLER_BINDS,
    FM_UPLOADS,
    FM_UPLOAD_BYTES,
    FM_UPLOADS_IDENTICAL,   /* uploads skipped: the GPU already held that content */
    FM_COPIES,              /* GPU-to-GPU copies and resolves */
    FM_COPY_BYTES,
    FM_READBACKS,
    FM_READBACK_BYTES,
    FM_READBACK_WANTED_BYTES, /* bytes of the read-backs inside the rectangle the CPU access asked for */
    FM_READBACKS_AVOIDED,   /* CPU accesses served without a readback (clear colour, capture, untouched Lock) */
    FM_CPU_POLYGONS,
    FM_GPU_POLYGONS,
    FM_CPU_FALLBACKS,
    FM_TEXTURE_HITS,
    FM_TEXTURE_MISSES,
    FM_PIPELINE_HITS,
    FM_PIPELINE_MISSES,
    FM_RT_PACKETS,          /* submissions handed to the render thread */
    FM_RT_FRAMES_ASYNC,     /* frames the render thread executed */
    FM_RT_FRAMES_SYNC,      /* frames executed on the guest thread (synchronous fallback) */
    FM_RT_BARRIERS,         /* waits for the render thread to go idle */
    FM_RT_SNAPSHOT_BYTES,   /* bytes copied into recorded commands (uploads, buffer writes) */
    FM_RT_PAYLOAD_BYTES,    /* bytes of the packets themselves */
    FM_RT_QUEUE_DEPTH,      /* packets pending right after each frame's submission, the executing one included */
    FM_COPY_HISTORY_BYTES,  /* GPU copies of the presented picture kept for a later front-buffer read */
    FM_COPY_WATER_BYTES,    /* GPU copies of the scene for water refraction (resolves included) */
    FM_COPY_RESOLVE_BYTES,  /* MSAA resolves before presentation */
    FM_COPY_TEXTURE_BYTES,  /* texture moves between arrays */
    FM_REC_GEOMETRY_BYTES,  /* vertex and index data written into recorded commands */
    FM_REC_TEXTURE_BYTES,   /* texture texels given to recorded UpdateSubresource calls */
    FM_REC_COMPOSITE_BYTES, /* CPU-drawn pixels given to recorded uploads */
    FM_REC_OTHER_BYTES,     /* constant, UI, video and other uploads */
    FM_REC_FRAMES,          /* frames recorded into command lists; none: the recorded bytes are not measured */
    FM_SHADER_BUILDS,       /* shaders compiled or pipelines created */
    FM_SHADER_CACHE_HITS,   /* of them, answered from a persistent cache */
    FM_FIRST_USE_BUILDS,    /* pipelines created at their first draw in a frame (a stall the prewarm missed) */
    FM_GUEST_IMPORTS,       /* 64-bit host: imports the presenting guest thread called */
    FM_GUEST_CLOCK_READS,   /* 64-bit host: clock reads its time split took */
    FM_COUNTERS
} fm_counter_t;

typedef enum {
    FM_T_SUBMIT,       /* CPU recording and submitting draws */
    FM_T_UPLOAD,
    FM_T_READBACK,     /* whole readbacks: pack, copy, wait, copy out */
    FM_T_SYNC,         /* CPU blocked on the GPU */
    FM_T_COMPOSITE,    /* CPU pixels drawn over the GPU picture */
    FM_T_TERRAIN,
    FM_T_PHYSICS,
    FM_T_AI,
    FM_T_CPU_POLYGONS,
    FM_T_RECORD,         /* closing the recorded commands for the render thread */
    FM_T_RENDER_EXEC,    /* render thread: whole execution of a frame's packets */
    FM_T_REPLAY,         /* render thread: replaying recorded commands (Present excluded) */
    FM_T_CONSUMER_WAIT,  /* render thread idle, waiting for work */
    FM_T_BARRIER_WAIT,   /* guest thread waiting for the render thread to go idle */
    FM_T_TEX_PREP_GUEST, /* texture conversion, alpha class, mipmaps and change hash at upload */
    FM_T_TEX_CONVERT,    /* of it, the conversion to BGRA */
    FM_T_TEX_MIPS,       /* of it, the mipmap build */
    FM_T_GUEST_LIFTED,     /* 64-bit host, presenting guest thread: lifted code and the host code it calls directly */
    FM_T_GUEST_IMPORTS,    /* host work inside its imports, the guest callbacks they make excluded */
    FM_T_GUEST_RELEASED,   /* the machine let go: sleeps, waits, yields */
    FM_T_GUEST_MACHINE,    /* waiting to take the machine back */
    FM_T_FLIP_TARGET,      /* 64-bit host Flip: the target's CPU and GPU pixels reconciled */
    FM_T_FLIP_FRONTEND,    /* the HD frontend and loading screen layers */
    FM_T_FLIP_HOST_LAYER,  /* the host overlay layer drawn on the CPU */
    FM_T_FLIP_PANEL,       /* the HUD and menus recorded for the GPU */
    FM_T_FLIP_PRESENT,     /* the renderer's frame: composition, effects, recording, submission, pacing */
    FM_T_FIRST_USE_BUILD,/* time in first-use pipeline creation inside frames */
    FM_TIMERS
} fm_timer_t;

typedef enum { FM_SCOPE_OVERLAY, FM_SCOPE_WINDOW, FM_SCOPE_SESSION, FM_SCOPE_GAMEPLAY, FM_SCOPES } fm_scope_t;

enum { FM_OVERLAY_OFF, FM_OVERLAY_FPS, FM_OVERLAY_PERF, FM_OVERLAY_MODES };

/* What fm_frame_presented closed: the overlay's 1 s window, the log's 5 s window. */
enum { FM_CLOSED_OVERLAY = 1u, FM_CLOSED_WINDOW = 2u };

#define FM_OVERLAY_MS 1000.0
#define FM_WINDOW_MS 5000.0
/* A frame interval this long is a stall (load, Alt+Tab, pause), not a frame: gameplay statistics restart after it. */
#define FM_STALL_MS 1000.0
#define FM_WARMUP_FRAMES 120u
#define FM_BIN_MS 0.1
#define FM_BINS 2000u

typedef struct {
    unsigned long long frames, rendered, stalls, gpu_samples;
    double seconds, fps, rendered_fps;
    double avg_ms, p50_ms, p95_ms, p99_ms, p999_ms, min_ms, max_ms;
    /* 1000 / the mean interval of the slowest ceil(1%) and ceil(0.1%) of the frames */
    double low1_fps, low01_fps;
    /* cpu: the guest thread's own time, frame interval minus present wait (render thread: minus the wait for a queue
     * slot instead) and minus the pacing wait. */
    double cpu_ms, cpu_max_ms, present_ms, present_max_ms;
    double producer_wait_ms, pacing_ms;
    /* Vulkan: the guest thread blocked for a frame slot or a swap-chain image (VSync with FIFO); not CPU time. */
    double swap_wait_ms;
    unsigned long long threaded_frames;
    unsigned queue_high_water;
    /* GPU execution: time the GPU spent on the frame's command buffers. GPU elapsed: the GPU timeline from the frame's
     * first timestamp to its last, any wait for the CPU in between included. */
    double gpu_ms, gpu_max_ms, gpu_elapsed_ms, gpu_elapsed_max_ms;
    unsigned long long gpu_elapsed_samples;
    double per_frame[FM_COUNTERS];
    double timer_ms[FM_TIMERS];
} fm_summary_t;

void fm_reset(void);

/* Detail (GPU timestamps, backend CPU timers) is collected only while the performance overlay or --perf-log asks for it. */
void fm_set_detail(int on);
int fm_detail(void);

void fm_count(fm_counter_t c, uint64_t n);
void fm_time(fm_timer_t t, double ms);
/* GPU frame times read back asynchronously, for an earlier frame. */
void fm_gpu_sample(double ms);
void fm_gpu_elapsed_sample(double ms);
/* The present call that is about to make a frame visible: how long the CPU waited in it. */
void fm_note_present(double ms);
void fm_frame_rendered(void);
/* The guest thread waited for a free render queue slot (frame queue backpressure). */
void fm_note_producer_wait(double ms);
/* The guest thread waited for the frame limit or the swap chain's latency object, before starting its next frame. */
void fm_note_pacing(double ms);
/* The guest thread waited for a frame slot's fence or a swap-chain image (Vulkan). */
void fm_note_swap_wait(double ms);
/* Frames from now on are executed by a render thread (1) or on the guest thread (0). */
void fm_set_render_thread(int on);
void fm_note_queue_depth(unsigned depth);
/* now_ms from a monotonic clock. Returns FM_CLOSED_* for the windows this frame completed. */
unsigned fm_frame_presented(double now_ms, int gameplay);
/* Whether the frame fm_frame_presented just closed counted in the gameplay scope, and its interval. */
int fm_last_frame_gameplay(double* interval_ms);

/* The guest sections of perf_sections.c since the last call, as FM_T_TERRAIN..FM_T_CPU_POLYGONS. */
void fm_sample_sections(void);

/* For FM_SCOPE_OVERLAY and FM_SCOPE_WINDOW: the last completed window. */
void fm_summary(fm_scope_t scope, fm_summary_t* out);

void fm_format_timing(const fm_summary_t* s, const char* label, char* out, size_t cap);
void fm_format_work(const fm_summary_t* s, char* out, size_t cap);
void fm_format_overlay(const fm_summary_t* s, char* out, size_t cap);
/* The render thread and pacing line; 0 (nothing written) when neither was active in the scope. */
int fm_format_threading(const fm_summary_t* s, char* out, size_t cap);
/* Texture preparation, copies by kind, recorded upload bytes and shader builds; 0 when the scope had none. */
int fm_format_resources(const fm_summary_t* s, unsigned workers, char* out, size_t cap);
/* The presenting guest thread's time by what held it (64-bit host); 0 when nobody measured it. clock_ns: one clock read. */
int fm_format_guest(const fm_summary_t* s, double clock_ns, char* out, size_t cap);
/* The 64-bit host's Flip split into its stages; 0 where nothing timed them. */
int fm_format_flip(const fm_summary_t* s, char* out, size_t cap);
/* The cost of one clock read the guest line charges to profiling. */
void fm_set_clock_cost(double ns);
/* The worker count fm_log_summary prints with the resources line. */
void fm_set_resource_workers(unsigned threads);

typedef void (*fm_log_fn)(const char* line);
/* The session and gameplay lines for the normal log. */
void fm_log_summary(fm_log_fn log);

/* Which slot of a timestamp query ring a frame may use. Results are collected only once ready, so a frame whose slot is
 * still in flight goes untimed instead of waiting. */
#define FM_GPU_RING 4
typedef struct {
    unsigned char pending[FM_GPU_RING];
    unsigned next, open; /* open: the timed frame's slot + 1 */
} fm_gpu_ring_t;

int fm_gpu_ring_next(const fm_gpu_ring_t* r, int wanted);
void fm_gpu_ring_opened(fm_gpu_ring_t* r, int slot);
int fm_gpu_ring_end(fm_gpu_ring_t* r);
void fm_gpu_ring_collected(fm_gpu_ring_t* r, int slot);

int fm_overlay_next(int mode);
const char* fm_overlay_name(int mode);
/* The F6 text both hosts draw: none when off, fps_text in FPS mode and until the overlay has a completed second. */
int fm_overlay_text(int mode, const char* fps_text, char* out, size_t cap);

#endif
