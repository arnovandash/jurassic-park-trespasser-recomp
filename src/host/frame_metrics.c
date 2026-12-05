#include "frame_metrics.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "perf_sections.h"

typedef struct {
    unsigned long long n, over_n;
    double sum, over_sum, min, max;
    uint32_t count[FM_BINS];
    double bin_sum[FM_BINS];
} fm_hist_t;

typedef struct {
    fm_hist_t interval;
    unsigned long long rendered, stalls, gpu_n, elapsed_n, threaded;
    double cpu_sum, cpu_max, present_sum, present_max, gpu_sum, gpu_max, elapsed_sum, elapsed_max;
    double producer_sum, pacing_sum, swap_sum;
    unsigned depth_max;
    double counters[FM_COUNTERS];
    double timers[FM_TIMERS];
} fm_acc_t;

static struct {
    int started, detail, render_thread;
    double last_now, window_start[2], pending_present, pending_producer, pending_pacing, pending_swap;
    unsigned depth;
    unsigned gameplay_run;
    int last_gameplay;
    double last_interval;
    uint64_t counters[FM_COUNTERS];
    double timers[FM_TIMERS];
    unsigned long long rendered;
    double section_prev[PS_COUNT];
    fm_acc_t open[FM_SCOPES];
    fm_acc_t last[2];
} F;

static void hist_add(fm_hist_t* h, double ms) {
    if (!h->n || ms < h->min) h->min = ms;
    if (ms > h->max) h->max = ms;
    h->n++;
    h->sum += ms;
    if (ms >= FM_BIN_MS * FM_BINS) {
        h->over_n++;
        h->over_sum += ms;
        return;
    }
    {
        size_t bin = (size_t)(ms / FM_BIN_MS);
        if (bin >= FM_BINS) bin = FM_BINS - 1u;
        h->count[bin]++;
        h->bin_sum[bin] += ms;
    }
}

/* Nearest rank (1-based); a bin answers with the mean of its samples. */
static double hist_rank(const fm_hist_t* h, unsigned long long rank) {
    unsigned long long seen = 0;
    for (size_t i = 0; i < FM_BINS; i++) {
        if (!h->count[i]) continue;
        seen += h->count[i];
        if (seen >= rank) return h->bin_sum[i] / (double)h->count[i];
    }
    return h->over_n ? h->over_sum / (double)h->over_n : h->max;
}

static unsigned long long rank_of(double fraction, unsigned long long n) {
    double r = ceil(fraction * (double)n - 1e-9);
    if (r < 1.0) return 1;
    if (r > (double)n) return n;
    return (unsigned long long)r;
}

static double hist_percentile(const fm_hist_t* h, double p) { return h->n ? hist_rank(h, rank_of(p, h->n)) : 0.0; }

/* The mean of the slowest ceil(fraction * n) samples. */
static double hist_slowest_mean(const fm_hist_t* h, double fraction) {
    unsigned long long want, left;
    double sum = 0.0;
    if (!h->n) return 0.0;
    want = left = rank_of(fraction, h->n);
    if (h->over_n) {
        unsigned long long take = left < h->over_n ? left : h->over_n;
        sum += h->over_sum / (double)h->over_n * (double)take;
        left -= take;
    }
    for (size_t i = FM_BINS; i-- > 0 && left;) {
        unsigned long long take;
        if (!h->count[i]) continue;
        take = left < h->count[i] ? left : h->count[i];
        sum += h->bin_sum[i] / (double)h->count[i] * (double)take;
        left -= take;
    }
    return sum / (double)want;
}

void fm_reset(void) {
    int detail = F.detail;
    memset(&F, 0, sizeof F);
    F.detail = detail;
    for (int i = 0; i < PS_COUNT; i++) F.section_prev[i] = perf_section_total_ms((perf_section_t)i);
}

void fm_set_detail(int on) { F.detail = on != 0; }

int fm_detail(void) { return F.detail; }

void fm_count(fm_counter_t c, uint64_t n) {
    if ((unsigned)c < FM_COUNTERS) F.counters[c] += n;
}

void fm_time(fm_timer_t t, double ms) {
    if ((unsigned)t < FM_TIMERS && ms > 0.0) F.timers[t] += ms;
}

static void gpu_add(double ms, int elapsed) {
    if (!(ms >= 0.0) || ms > 1e6) return;
    for (int s = 0; s < FM_SCOPES; s++) {
        fm_acc_t* a = &F.open[s];
        if (s == FM_SCOPE_GAMEPLAY && F.gameplay_run < FM_WARMUP_FRAMES) continue;
        if (elapsed) {
            a->elapsed_n++;
            a->elapsed_sum += ms;
            if (ms > a->elapsed_max) a->elapsed_max = ms;
        } else {
            a->gpu_n++;
            a->gpu_sum += ms;
            if (ms > a->gpu_max) a->gpu_max = ms;
        }
    }
}

void fm_gpu_sample(double ms) { gpu_add(ms, 0); }

void fm_gpu_elapsed_sample(double ms) { gpu_add(ms, 1); }

int fm_gpu_ring_next(const fm_gpu_ring_t* r, int wanted) {
    if (!wanted || r->open || r->pending[r->next % FM_GPU_RING]) return -1;
    return (int)(r->next % FM_GPU_RING);
}

void fm_gpu_ring_opened(fm_gpu_ring_t* r, int slot) {
    if (slot >= 0 && slot < FM_GPU_RING) r->open = (unsigned)slot + 1u;
}

int fm_gpu_ring_end(fm_gpu_ring_t* r) {
    int slot = (int)r->open - 1;
    if (slot < 0) return -1;
    r->pending[slot] = 1;
    r->next = ((unsigned)slot + 1u) % FM_GPU_RING;
    r->open = 0;
    return slot;
}

void fm_gpu_ring_collected(fm_gpu_ring_t* r, int slot) {
    if (slot >= 0 && slot < FM_GPU_RING) r->pending[slot] = 0;
}

void fm_note_present(double ms) {
    if (ms > 0.0) F.pending_present += ms;
}

void fm_frame_rendered(void) { F.rendered++; }

void fm_note_producer_wait(double ms) {
    if (ms > 0.0) F.pending_producer += ms;
}

void fm_note_pacing(double ms) {
    if (ms > 0.0) F.pending_pacing += ms;
}

void fm_note_swap_wait(double ms) {
    if (ms > 0.0) F.pending_swap += ms;
}

void fm_set_render_thread(int on) { F.render_thread = on != 0; }

void fm_note_queue_depth(unsigned depth) {
    F.depth = depth;
    F.counters[FM_RT_QUEUE_DEPTH] += depth;
}

void fm_sample_sections(void) {
    double now[PS_COUNT], d[PS_COUNT];
    for (int i = 0; i < PS_COUNT; i++) {
        now[i] = perf_section_total_ms((perf_section_t)i);
        d[i] = now[i] - F.section_prev[i];
        F.section_prev[i] = now[i];
    }
    fm_time(FM_T_TERRAIN, d[PS_TERRAIN_UPDATE]);
    fm_time(FM_T_PHYSICS, d[PS_PHYSICS_HUMAN_IDOF] + d[PS_PHYSICS_ANIMAL_IDOF]);
    fm_time(FM_T_AI, d[PS_AI]);
    fm_time(FM_T_CPU_POLYGONS, d[PS_CPU_POLYGONS]);
}

static void frame_into(fm_acc_t* a, double interval, double cpu, double present, int stall) {
    hist_add(&a->interval, interval);
    a->rendered += F.rendered;
    a->threaded += F.render_thread != 0;
    a->producer_sum += F.pending_producer;
    a->pacing_sum += F.pending_pacing;
    a->swap_sum += F.pending_swap;
    if (F.depth > a->depth_max) a->depth_max = F.depth;
    a->stalls += stall != 0;
    a->cpu_sum += cpu;
    if (cpu > a->cpu_max) a->cpu_max = cpu;
    a->present_sum += present;
    if (present > a->present_max) a->present_max = present;
    for (int i = 0; i < FM_COUNTERS; i++) a->counters[i] += (double)F.counters[i];
    for (int i = 0; i < FM_TIMERS; i++) a->timers[i] += F.timers[i];
}

static void clear_frame(void) {
    memset(F.counters, 0, sizeof F.counters);
    memset(F.timers, 0, sizeof F.timers);
    F.rendered = 0;
    F.pending_present = 0.0;
    F.pending_producer = 0.0;
    F.pending_pacing = 0.0;
    F.pending_swap = 0.0;
    F.depth = 0;
}

unsigned fm_frame_presented(double now_ms, int gameplay) {
    double interval, cpu, present = F.pending_present, waited;
    unsigned closed = 0;
    int stall;
    fm_sample_sections();
    if (!F.started) {
        F.started = 1;
        F.last_now = F.window_start[0] = F.window_start[1] = now_ms;
        clear_frame();
        return 0;
    }
    interval = now_ms - F.last_now;
    if (interval < 0.0) interval = 0.0;
    F.last_now = now_ms;
    if (present > interval) present = interval;
    /* With a render thread the Present call runs beside the guest thread: what the guest waited for is a queue slot. */
    waited = (F.render_thread ? F.pending_producer : present) + F.pending_pacing + F.pending_swap;
    cpu = waited < interval ? interval - waited : 0.0;
    stall = interval >= FM_STALL_MS;
    F.last_interval = interval;
    F.last_gameplay = 0;
    frame_into(&F.open[FM_SCOPE_OVERLAY], interval, cpu, present, stall);
    frame_into(&F.open[FM_SCOPE_WINDOW], interval, cpu, present, stall);
    frame_into(&F.open[FM_SCOPE_SESSION], interval, cpu, present, stall);
    if (gameplay && !stall) {
        if (F.gameplay_run >= FM_WARMUP_FRAMES) {
            frame_into(&F.open[FM_SCOPE_GAMEPLAY], interval, cpu, present, 0);
            F.last_gameplay = 1;
        } else {
            F.gameplay_run++;
        }
    } else {
        F.gameplay_run = 0;
    }
    clear_frame();
    for (int w = 0; w < 2; w++) {
        if (now_ms - F.window_start[w] < (w ? FM_WINDOW_MS : FM_OVERLAY_MS)) continue;
        F.last[w] = F.open[w];
        memset(&F.open[w], 0, sizeof F.open[w]);
        F.window_start[w] = now_ms;
        closed |= w ? FM_CLOSED_WINDOW : FM_CLOSED_OVERLAY;
    }
    return closed;
}

int fm_last_frame_gameplay(double* interval_ms) {
    if (interval_ms) *interval_ms = F.last_interval;
    return F.last_gameplay;
}

void fm_summary(fm_scope_t scope, fm_summary_t* out) {
    const fm_acc_t* a;
    const fm_hist_t* h;
    double frames, slow1, slow01;
    memset(out, 0, sizeof *out);
    if ((unsigned)scope >= FM_SCOPES) return;
    a = scope <= FM_SCOPE_WINDOW ? &F.last[scope] : &F.open[scope];
    h = &a->interval;
    frames = h->n ? (double)h->n : 1.0;
    out->frames = h->n;
    out->rendered = a->rendered;
    out->stalls = a->stalls;
    out->gpu_samples = a->gpu_n;
    out->seconds = h->sum / 1000.0;
    if (out->seconds > 0.0) {
        out->fps = (double)h->n / out->seconds;
        out->rendered_fps = (double)a->rendered / out->seconds;
    }
    if (a->gpu_n) {
        out->gpu_ms = a->gpu_sum / (double)a->gpu_n;
        out->gpu_max_ms = a->gpu_max;
    }
    out->gpu_elapsed_samples = a->elapsed_n;
    if (a->elapsed_n) {
        out->gpu_elapsed_ms = a->elapsed_sum / (double)a->elapsed_n;
        out->gpu_elapsed_max_ms = a->elapsed_max;
    }
    if (!h->n) return;
    out->avg_ms = h->sum / frames;
    out->p50_ms = hist_percentile(h, 0.50);
    out->p95_ms = hist_percentile(h, 0.95);
    out->p99_ms = hist_percentile(h, 0.99);
    out->p999_ms = hist_percentile(h, 0.999);
    out->min_ms = h->min;
    out->max_ms = h->max;
    slow1 = hist_slowest_mean(h, 0.01);
    slow01 = hist_slowest_mean(h, 0.001);
    out->low1_fps = slow1 > 0.0 ? 1000.0 / slow1 : 0.0;
    out->low01_fps = slow01 > 0.0 ? 1000.0 / slow01 : 0.0;
    out->cpu_ms = a->cpu_sum / frames;
    out->cpu_max_ms = a->cpu_max;
    out->present_ms = a->present_sum / frames;
    out->present_max_ms = a->present_max;
    out->producer_wait_ms = a->producer_sum / frames;
    out->pacing_ms = a->pacing_sum / frames;
    out->swap_wait_ms = a->swap_sum / frames;
    out->threaded_frames = a->threaded;
    out->queue_high_water = a->depth_max;
    for (int i = 0; i < FM_COUNTERS; i++) out->per_frame[i] = a->counters[i] / frames;
    for (int i = 0; i < FM_TIMERS; i++) out->timer_ms[i] = a->timers[i] / frames;
}

static void hit_rate(double hits, double misses, char* out, size_t cap) {
    if (hits + misses <= 0.0) snprintf(out, cap, "n/a");
    else snprintf(out, cap, "%.1f%% hits (%.2f misses per frame)", 100.0 * hits / (hits + misses), misses);
}

static void gpu_text(double ms, double max, unsigned long long n, char* out, size_t cap) {
    if (n) snprintf(out, cap, "%.2f ms (max %.2f, %llu samples)", ms, max, n);
    else snprintf(out, cap, "N/A");
}

void fm_format_timing(const fm_summary_t* s, const char* label, char* out, size_t cap) {
    char gpu[64], elapsed[64];
    size_t used;
    if (!cap) return;
    gpu_text(s->gpu_ms, s->gpu_max_ms, s->gpu_samples, gpu, sizeof gpu);
    gpu_text(s->gpu_elapsed_ms, s->gpu_elapsed_max_ms, s->gpu_elapsed_samples, elapsed, sizeof elapsed);
    snprintf(out, cap, "%s: %llu frames in %.1f s, %.1f FPS presented (%.1f rendered), %llu stalls | frame avg %.2f ms, "
             "p50 %.2f, p95 %.2f, p99 %.2f, p99.9 %.2f, max %.2f | 1%% low %.1f FPS, 0.1%% low %.1f FPS | CPU %.2f ms "
             "(max %.2f), present wait %.2f ms (max %.2f), GPU execution %s, GPU elapsed %s", label, s->frames, s->seconds, s->fps, s->rendered_fps,
             s->stalls, s->avg_ms, s->p50_ms, s->p95_ms, s->p99_ms, s->p999_ms, s->max_ms, s->low1_fps, s->low01_fps, s->cpu_ms,
             s->cpu_max_ms, s->present_ms, s->present_max_ms, gpu, elapsed);
    used = strlen(out);
    if (s->swap_wait_ms > 0.0 && used + 1 < cap)
        snprintf(out + used, cap - used, ", swap-chain and frame-slot wait %.2f ms", s->swap_wait_ms);
}

void fm_format_work(const fm_summary_t* s, char* out, size_t cap) {
    const double* c = s->per_frame;
    const double* t = s->timer_ms;
    char textures[64], pipelines[64], inside[24];
    if (!cap) return;
    if (c[FM_READBACK_BYTES] > 0.0 && c[FM_READBACK_WANTED_BYTES] > 0.0)
        snprintf(inside, sizeof inside, "%.0f%%", 100.0 * c[FM_READBACK_WANTED_BYTES] / c[FM_READBACK_BYTES]);
    else
        snprintf(inside, sizeof inside, "n/a");
    hit_rate(c[FM_TEXTURE_HITS], c[FM_TEXTURE_MISSES], textures, sizeof textures);
    hit_rate(c[FM_PIPELINE_HITS], c[FM_PIPELINE_MISSES], pipelines, sizeof pipelines);
    snprintf(out, cap, "per frame: draw calls %.0f, batches %.1f, state changes %.0f (redundant sets %.0f, batch breaks "
             "%.1f, %.1f of them to the same GPU state), texture/sampler binds %.1f/%.1f | uploads %.2f (%.3f MB, %.2f "
             "skipped as identical), GPU copies %.2f (%.2f MB), readbacks %.3f (%.3f MB, %s inside the asked "
             "rectangle, %.2f ms, %.2f ms waiting for the GPU), CPU accesses served without readback %.2f | CPU polygons "
             "%.1f, GPU polygons %.1f, CPU fallbacks %.2f | texture cache %s, pipeline cache %s | submit %.2f ms, "
             "uploads %.2f ms, composite %.2f ms | terrain %.2f ms, physics %.2f ms, AI %.2f ms, CPU polygons %.2f ms",
             c[FM_DRAW_CALLS], c[FM_BATCHES], c[FM_STATE_CHANGES], c[FM_STATE_REDUNDANT], c[FM_STATE_BREAKS],
             c[FM_STATE_BREAKS_SAME], c[FM_TEXTURE_BINDS], c[FM_SAMPLER_BINDS], c[FM_UPLOADS], c[FM_UPLOAD_BYTES] / 1048576.0,
             c[FM_UPLOADS_IDENTICAL], c[FM_COPIES], c[FM_COPY_BYTES] / 1048576.0, c[FM_READBACKS],
             c[FM_READBACK_BYTES] / 1048576.0, inside, t[FM_T_READBACK], t[FM_T_SYNC], c[FM_READBACKS_AVOIDED],
             c[FM_CPU_POLYGONS], c[FM_GPU_POLYGONS], c[FM_CPU_FALLBACKS], textures, pipelines, t[FM_T_SUBMIT],
             t[FM_T_UPLOAD], t[FM_T_COMPOSITE], t[FM_T_TERRAIN], t[FM_T_PHYSICS], t[FM_T_AI], t[FM_T_CPU_POLYGONS]);
}

void fm_format_overlay(const fm_summary_t* s, char* out, size_t cap) {
    const double* c = s->per_frame;
    const double* t = s->timer_ms;
    char gpu[24], elapsed[24];
    if (!cap) return;
    if (s->gpu_samples) snprintf(gpu, sizeof gpu, "%.1f", s->gpu_ms);
    else snprintf(gpu, sizeof gpu, "N/A");
    if (s->gpu_elapsed_samples) snprintf(elapsed, sizeof elapsed, "%.1f", s->gpu_elapsed_ms);
    else snprintf(elapsed, sizeof elapsed, "N/A");
    snprintf(out, cap, "FPS %.1f | %.2f ms\n1%% low %.1f | 0.1%% low %.1f\nCPU %.1f | present wait %.1f ms\n"
             "GPU execution %s | elapsed %s ms\ndraws %.0f | batches %.0f\nuploads %.1f (%.2f MB) | readbacks %.2f\n"
             "CPU/GPU polygons %.0f/%.0f\nterrain %.1f | physics %.1f | AI %.1f ms", s->fps, s->avg_ms, s->low1_fps,
             s->low01_fps, s->cpu_ms, s->present_ms, gpu, elapsed, c[FM_DRAW_CALLS], c[FM_BATCHES], c[FM_UPLOADS], c[FM_UPLOAD_BYTES] / 1048576.0,
             c[FM_READBACKS], c[FM_CPU_POLYGONS], c[FM_GPU_POLYGONS], t[FM_T_TERRAIN], t[FM_T_PHYSICS], t[FM_T_AI]);
    if (s->threaded_frames || s->pacing_ms > 0.0) {
        size_t used = strlen(out);
        if (used + 1 < cap)
            snprintf(out + used, cap - used, "\nqueue %.1f | slot wait %.1f | pacing %.1f ms", c[FM_RT_QUEUE_DEPTH],
                     s->producer_wait_ms, s->pacing_ms);
    }
}

int fm_format_threading(const fm_summary_t* s, char* out, size_t cap) {
    const double* c = s->per_frame;
    const double* t = s->timer_ms;
    char recorded[32];
    if (!cap) return 0;
    out[0] = 0;
    if (!s->frames || (!s->threaded_frames && s->pacing_ms <= 0.0)) return 0;
    if (c[FM_REC_FRAMES] > 0.0) snprintf(recorded, sizeof recorded, "%.3f MB", c[FM_RT_SNAPSHOT_BYTES] / 1048576.0);
    else snprintf(recorded, sizeof recorded, "n/a");
    snprintf(out, cap, "render thread %.0f%% of frames (%.2f executed there, %.2f on the guest thread) | guest thread %.2f ms, "
             "queue slot wait %.2f ms, pacing wait %.2f ms, waits for an idle render thread %.2f ms (%.2f) | recording "
             "closed %.2f ms, render thread busy %.2f ms (replay %.2f ms), idle %.2f ms | packets pending after a "
             "frame's submission %.2f (high %u), packets %.2f (%.0f bytes), upload data recorded %s",
             100.0 * (double)s->threaded_frames / (double)s->frames, c[FM_RT_FRAMES_ASYNC], c[FM_RT_FRAMES_SYNC], s->cpu_ms,
             s->producer_wait_ms, s->pacing_ms, t[FM_T_BARRIER_WAIT], c[FM_RT_BARRIERS], t[FM_T_RECORD], t[FM_T_RENDER_EXEC],
             t[FM_T_REPLAY], t[FM_T_CONSUMER_WAIT], c[FM_RT_QUEUE_DEPTH], s->queue_high_water,
             c[FM_RT_PACKETS], c[FM_RT_PAYLOAD_BYTES], recorded);
    return 1;
}

static double s_clock_ns;

void fm_set_clock_cost(double ns) { s_clock_ns = ns; }

/* Exclusive shares of the frame: they add up to the guest thread's frame time, unlike the inclusive import timings. */
int fm_format_guest(const fm_summary_t* s, double clock_ns, char* out, size_t cap) {
    const double* c = s->per_frame;
    const double* t = s->timer_ms;
    if (!cap) return 0;
    out[0] = 0;
    if (!s->frames || c[FM_GUEST_IMPORTS] <= 0.0) return 0;
    snprintf(out, cap, "guest thread per frame (exclusive): lifted code %.2f ms, host imports %.2f ms (%.0f calls, %.2f us each), "
             "machine released %.2f ms (sleeps, waits, yields), machine lock wait %.2f ms | profiling about %.3f ms "
             "(%.0f clock reads of %.0f ns)",
             t[FM_T_GUEST_LIFTED], t[FM_T_GUEST_IMPORTS], c[FM_GUEST_IMPORTS], 1000.0 * t[FM_T_GUEST_IMPORTS] / c[FM_GUEST_IMPORTS],
             t[FM_T_GUEST_RELEASED], t[FM_T_GUEST_MACHINE], c[FM_GUEST_CLOCK_READS] * clock_ns / 1e6, c[FM_GUEST_CLOCK_READS], clock_ns);
    return 1;
}

int fm_format_flip(const fm_summary_t* s, char* out, size_t cap) {
    const double* t = s->timer_ms;
    if (!cap) return 0;
    out[0] = 0;
    if (!s->frames || t[FM_T_FLIP_PRESENT] <= 0.0) return 0;
    snprintf(out, cap, "Flip per frame: target sync %.2f ms, frontend %.2f ms, host layer %.2f ms, renderer frame %.2f ms (of it the HUD and "
             "menus recorded for the GPU %.2f ms)",
             t[FM_T_FLIP_TARGET], t[FM_T_FLIP_FRONTEND], t[FM_T_FLIP_HOST_LAYER], t[FM_T_FLIP_PRESENT], t[FM_T_FLIP_PANEL]);
    return 1;
}

static unsigned s_resource_workers;

void fm_set_resource_workers(unsigned threads) { s_resource_workers = threads; }

int fm_format_resources(const fm_summary_t* s, unsigned workers, char* out, size_t cap) {
    const double* c = s->per_frame;
    const double* t = s->timer_ms;
    const double mb = 1048576.0;
    char recorded[160];
    if (!cap) return 0;
    out[0] = 0;
    if (!s->frames) return 0;
    if (t[FM_T_TEX_PREP_GUEST] <= 0.0 &&
        c[FM_COPY_HISTORY_BYTES] + c[FM_COPY_WATER_BYTES] + c[FM_COPY_RESOLVE_BYTES] + c[FM_COPY_TEXTURE_BYTES] <= 0.0 &&
        c[FM_REC_GEOMETRY_BYTES] + c[FM_REC_TEXTURE_BYTES] + c[FM_REC_COMPOSITE_BYTES] + c[FM_REC_OTHER_BYTES] <= 0.0 &&
        c[FM_SHADER_BUILDS] <= 0.0)
        return 0;
    if (c[FM_REC_FRAMES] > 0.0)
        snprintf(recorded, sizeof recorded, "geometry %.3f MB, textures %.3f MB, CPU pixels %.3f MB, other %.3f MB",
                 c[FM_REC_GEOMETRY_BYTES] / mb, c[FM_REC_TEXTURE_BYTES] / mb, c[FM_REC_COMPOSITE_BYTES] / mb,
                 c[FM_REC_OTHER_BYTES] / mb);
    else
        snprintf(recorded, sizeof recorded, "n/a (no command lists recorded)");
    snprintf(out, cap, "resources per frame: texture preparation %.3f ms (conversion %.3f, mipmaps %.3f) | GPU copies: "
             "presented-picture history %.2f MB, water scene %.2f MB, MSAA resolves %.2f MB, texture moves %.2f MB | "
             "recorded upload data: %s | shader and pipeline builds %.3f (%.3f from a persistent cache), first use in a "
             "frame %.3f (%.3f ms), %u worker threads",
             t[FM_T_TEX_PREP_GUEST], t[FM_T_TEX_CONVERT], t[FM_T_TEX_MIPS], c[FM_COPY_HISTORY_BYTES] / mb,
             c[FM_COPY_WATER_BYTES] / mb, c[FM_COPY_RESOLVE_BYTES] / mb, c[FM_COPY_TEXTURE_BYTES] / mb, recorded,
             c[FM_SHADER_BUILDS], c[FM_SHADER_CACHE_HITS], c[FM_FIRST_USE_BUILDS], t[FM_T_FIRST_USE_BUILD], workers);
    return 1;
}

static void log_scope(fm_log_fn log, fm_scope_t scope, const char* label) {
    fm_summary_t s;
    char line[1600];
    fm_summary(scope, &s);
    if (!s.frames) return;
    fm_format_timing(&s, label, line, sizeof line);
    log(line);
    fm_format_work(&s, line, sizeof line);
    log(line);
    if (fm_format_threading(&s, line, sizeof line)) log(line);
    if (fm_format_guest(&s, s_clock_ns, line, sizeof line)) log(line);
    if (fm_format_flip(&s, line, sizeof line)) log(line);
    if (fm_format_resources(&s, s_resource_workers, line, sizeof line)) log(line);
}

void fm_log_summary(fm_log_fn log) {
    if (!log) return;
    log_scope(log, FM_SCOPE_SESSION, "session");
    log_scope(log, FM_SCOPE_GAMEPLAY, "gameplay (after 120 frames in a level, stalls left out)");
}

int fm_overlay_next(int mode) { return mode >= 0 && mode < FM_OVERLAY_MODES - 1 ? mode + 1 : FM_OVERLAY_OFF; }

int fm_overlay_text(int mode, const char* fps_text, char* out, size_t cap) {
    fm_summary_t s;
    if (mode == FM_OVERLAY_OFF || !fps_text || !out || !cap) return 0;
    if (mode == FM_OVERLAY_PERF) {
        fm_summary(FM_SCOPE_OVERLAY, &s);
        if (s.frames) {
            fm_format_overlay(&s, out, cap);
            return 1;
        }
    }
    snprintf(out, cap, "%s", fps_text);
    return 1;
}

const char* fm_overlay_name(int mode) {
    switch (mode) {
    case FM_OVERLAY_FPS: return "FPS";
    case FM_OVERLAY_PERF: return "performance";
    default: return "off";
    }
}
