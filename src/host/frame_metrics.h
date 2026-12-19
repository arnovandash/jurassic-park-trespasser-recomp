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
    FM_TARGET_FILLED_PIXELS,  /* 64-bit host: CPU-copy pixels of a render target set by a capture or synthesis */
    FM_TARGET_SCANNED_PIXELS, /* 64-bit host: CPU-copy pixels compared to find what the CPU drew */
    FM_TARGET_FILL_SKIPPED_PIXELS, /* 64-bit host: capture pixels left alone, the copy and reference already held the mark */
    FM_TARGET_PARALLEL_SCANS,      /* 64-bit host: compares split into row bands on the resource workers */
    FM_GPU_TEXTURES_CREATED,  /* 64-bit host: renderer textures of every kind; the hits and misses are the guest's surfaces */
    FM_FILE_READS,            /* 64-bit host: the guest's ReadFile calls */
    FM_FILE_READ_BYTES,
    FM_TARGET_PARALLEL_FILLS,      /* 64-bit host: captures split into tile-row bands on the resource workers */
    FM_CPU_POLYGON_PIXELS,         /* 64-bit host: box pixels of the CPU polygons drawn into a screen raster */
    FM_UPLOADS_NEW,                /* 64-bit host: texture uploads that created the GPU texture */
    FM_UPLOADS_FULL,               /* 64-bit host: whole-texture re-uploads (change of format, key, palette or stale) */
    FM_UPLOADS_PARTIAL,            /* 64-bit host: dirty-rectangle updates */
    FM_UPLOADS_DEMOTED,            /* 64-bit host: textures turned dynamic (mips dropped) by repeated uploads */
    FM_TEXTURE_BANDED_UPLOADS,     /* 64-bit host: texture conversions and mip chains split into row bands on the workers */
    FM_GAME_MESH_POLYGONS,         /* 64-bit host: polygons of static and movable meshes offered to the host and left to the game */
    FM_IMPOSTORS_BUILT,            /* objects the image cache turned from 3D into an impostor, each one rendered and uploaded */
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
    FM_T_GUEST_ON_CPU,     /* of the four above, the time the thread was running on a processor */
    FM_T_FLIP_TARGET,      /* 64-bit host Flip: the target's CPU and GPU pixels reconciled */
    FM_T_FLIP_FRONTEND,    /* the HD frontend and loading screen layers */
    FM_T_FLIP_HOST_LAYER,  /* the host overlay layer drawn on the CPU */
    FM_T_FLIP_PANEL,       /* the HUD and menus recorded for the GPU */
    FM_T_FLIP_PRESENT,     /* the renderer's frame: composition, effects, recording, submission, pacing */
    FM_T_FIRST_USE_BUILD,/* time in first-use pipeline creation inside frames */
    FM_T_RASTER_LOCK,    /* 64-bit host: the CPU polygon Lock path of the guest thread */
    FM_T_DRAW_RECORD,    /* recorded DrawPrimitive calls: the record (one in eight timed, scaled) */
    FM_T_DRAW_REPLAY,    /* the replay of the recorded draws, wherever the flush ran */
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

/* The GPU timeline of a frame between timestamps: the scene's draws, the water composition, the copy of the picture into
 * the window's frame (gamma), ambient occlusion with the geometry overlay, and the window pass (panel, frontend,
 * overlays, bars). Gaps where the GPU waited for the CPU fall inside the stage that was open. */
typedef enum { FM_GPU_SCENE, FM_GPU_WATER, FM_GPU_COMPOSE, FM_GPU_AO, FM_GPU_WINDOW, FM_GPU_STAGES } fm_gpu_stage_t;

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
    unsigned long long gpu_elapsed_samples, gpu_stage_samples;
    double gpu_stage_ms[FM_GPU_STAGES];
    double per_frame[FM_COUNTERS];
    double timer_ms[FM_TIMERS];
} fm_summary_t;

void fm_reset(void);

/* Detail (GPU timestamps, backend CPU timers) is collected only while the performance overlay or --perf-log asks for it. */
void fm_set_detail(int on);
int fm_detail(void);
/* Deep telemetry: sampled stage timers inside hot host paths (draws, imports). Off unless --perf-log asks and JPT_PERF_DETAIL is not off. */
void fm_set_deep(int on);
int fm_deep(void);

void fm_count(fm_counter_t c, uint64_t n);
void fm_time(fm_timer_t t, double ms);
/* GPU frame times read back asynchronously, for an earlier frame. */
void fm_gpu_sample(double ms);
void fm_gpu_elapsed_sample(double ms);
/* ms[FM_GPU_STAGES]: the stages of one frame's GPU timeline; a stage without a timestamp is 0. */
void fm_gpu_stage_sample(const double* ms);
/* The same from the Vulkan renderers' timestamp sums over `samples` frames: the scene, everything after the scene (post), its
 * ambient occlusion and the window layers with the present. The composition stage is what remains of post; Vulkan does not
 * time the water composition apart from the scene. */
void fm_gpu_stage_sample_sums(double scene_ms, double post_ms, double ao_ms, double window_ms, double samples);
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
/* The GPU timeline split by stage; 0 where no frame carried stage timestamps. */
int fm_format_gpu_stages(const fm_summary_t* s, char* out, size_t cap);
/* The cost of one clock read the guest line charges to profiling. */
void fm_set_clock_cost(double ns);
/* The worker count fm_log_summary prints with the resources line. */
void fm_set_resource_workers(unsigned threads);

typedef void (*fm_log_fn)(const char* line);
/* The session and gameplay lines for the normal log, then the gameplay pacing and its slowest frames. */
void fm_log_summary(fm_log_fn log);

#define FM_PACING_LIMITS 6
#define FM_PACING_SPANS 3
#define FM_SLOW_FRAME_MS 33.33
#define FM_SLOW_KEEP 8u
extern const double fm_pacing_limit_ms[FM_PACING_LIMITS];
extern const unsigned fm_pacing_span_s[FM_PACING_SPANS];

typedef struct {
    double at_s, interval_ms, cpu_ms, present_ms, memory_available_mb;
    double queue_wait_ms, pacing_wait_ms, swap_wait_ms; /* what the guest thread waited for inside the interval */
    int memory_low;
    double timers[FM_TIMERS];
    uint64_t counters[FM_COUNTERS];
} fm_slow_frame_t;

/* The frames of the gameplay scope inside or over the 60 FPS budget (fm_pacing_limit_ms[0]): their counts, summed
 * intervals, timers and counters, so the two classes can be compared per frame. */
#define FM_BUDGET_MS 16.67
/* The CPU polygons drawn into the screen by family: the function that locked the screen for them. The last slot takes
 * every family past the others, under family 0. */
#define FM_FAMILIES 32u
typedef struct {
    unsigned long long polygons, pixels;
    double ms;
} fm_family_cost_t;
typedef struct {
    unsigned long long frames;
    double interval_ms, timers[FM_TIMERS];
    uint64_t counters[FM_COUNTERS];
    fm_family_cost_t families[FM_FAMILIES];
} fm_budget_class_t;

/* The gameplay scope's frame pacing. A profiler that counts every gameplay frame sees frames + warmup_frames + stall_frames. */
typedef struct {
    unsigned long long frames, warmup_frames, stall_frames, over[FM_PACING_LIMITS];
    unsigned long long slow_frames, memory_low_frames, slow_memory_low;
    /* The mean frame time of the slowest unbroken gameplay run of at least fm_pacing_span_s seconds and when it ended,
     * in session seconds; 0 while no run was that long. */
    double worst_ms[FM_PACING_SPANS], worst_end_s[FM_PACING_SPANS];
    unsigned kept;
    fm_slow_frame_t slow[FM_SLOW_KEEP]; /* the slowest frames over FM_SLOW_FRAME_MS, slowest first */
    fm_budget_class_t within_budget, over_budget;
    uint32_t family[FM_FAMILIES];
    unsigned family_count;
} fm_pacing_t;

void fm_pacing(fm_pacing_t* out);
/* The host's latest memory sample, which the slow frames carry. */
void fm_note_memory(int low, double available_mb);
int fm_format_pacing(const fm_pacing_t* p, char* out, size_t cap);
void fm_format_slow_frame(const fm_slow_frame_t* f, unsigned rank, char* out, size_t cap);
/* What the frames over FM_BUDGET_MS spent more than the frames inside it, by timer and counter, largest growth first;
 * 0 (nothing written) while no gameplay frame was over the budget. */
int fm_format_budget(const fm_pacing_t* p, char* out, size_t cap);
/* One CPU polygon drawn into the screen: its family, box pixels and time inside DrawPolygon. */
void fm_cpu_polygon(uint32_t family, uint64_t pixels, double ms);
/* The CPU polygon families per gameplay frame inside and over the budget, costliest over it first; 0 as fm_format_budget. */
int fm_format_families(const fm_pacing_t* p, char* out, size_t cap);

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
