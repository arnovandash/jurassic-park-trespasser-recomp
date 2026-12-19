#include "linux_replay.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#define RELAX() _mm_pause()
#else
#define RELAX() ((void)0)
#endif

#include "jpt_sync.h"
#include "jpt_worker_pool.h"

/* A job is a few tens of microseconds, less than a thread takes to wake: both sides spin before they sleep, briefly where
 * spinning would take processors the guest needs. */
static struct {
    unsigned spin_us;
    int wanted; /* 0: ask the environment; 1: off; 2: on */
    jpt_thread_t* thread;
    jpt_waitable_t *work, *done;
    uint32_t submitted, finished; /* job numbers, published with release order */
    int quit;
    uint64_t worker_id;
    void (*job)(void*);
    void* arg;
    const lx_gpu_ops_t* real;
    lx_gpu_ops_t ops;
    lx_replay_stats_t stats;
} R;

static uint32_t load(const uint32_t* v) { return __atomic_load_n(v, __ATOMIC_ACQUIRE); }
static int quitting(void) { return __atomic_load_n(&R.quit, __ATOMIC_ACQUIRE); }

/* 1 once *v leaves `from` within the spin window. */
static int spin_past(const uint32_t* v, uint32_t from) {
    const uint64_t until = jpt_counter() + jpt_counter_frequency() * R.spin_us / 1000000u;
    do {
        for (int i = 0; i < 32; i++) {
            if (load(v) != from) return 1;
            RELAX();
        }
    } while (jpt_counter() < until && !quitting());
    return load(v) != from;
}

static uint32_t worker(void* unused) {
    uint32_t seen = 0;
    (void)unused;
    __atomic_store_n(&R.worker_id, jpt_thread_id(), __ATOMIC_RELEASE);
    while (!quitting()) {
        if (!spin_past(&R.submitted, seen)) {
            jpt_wait(R.work, JPT_INFINITE);
            continue;
        }
        seen = load(&R.submitted);
        const uint64_t began = jpt_counter();
        R.job(R.arg);
        R.stats.busy_ms += (double)(jpt_counter() - began) * 1000.0 / (double)jpt_counter_frequency();
        __atomic_store_n(&R.finished, seen, __ATOMIC_RELEASE);
        jpt_event_set(R.done);
    }
    return 0;
}

static int started(void) {
    if (R.thread) return 1;
    const unsigned processors = jpt_wp_logical_processors();
    if (processors < 4) return 0;
    R.spin_us = processors >= 12 ? 200u : 20u;
    if (!R.work) R.work = jpt_event_new(0, 0);
    if (!R.done) R.done = jpt_event_new(0, 0);
    if (!R.work || !R.done) return 0;
    R.quit = 0;
    R.submitted = R.finished = 0;
    R.thread = jpt_thread_create(worker, NULL);
    return R.thread != NULL;
}

int lx_replay_idle(void) { return load(&R.finished) == R.submitted; }

void lx_replay_submit(void (*job)(void*), void* arg) {
    R.job = job;
    R.arg = arg;
    R.stats.jobs++;
    __atomic_store_n(&R.submitted, R.submitted + 1u, __ATOMIC_RELEASE);
    jpt_event_set(R.work);
}

void lx_replay_wait(void) {
    if (!R.thread || lx_replay_idle() || jpt_thread_id() == __atomic_load_n(&R.worker_id, __ATOMIC_ACQUIRE)) return;
    const uint64_t began = jpt_counter();
    const uint32_t target = R.submitted;
    for (uint32_t at = load(&R.finished); at != target; at = load(&R.finished))
        if (!spin_past(&R.finished, at)) jpt_wait(R.done, 1);
    R.stats.waits++;
    R.stats.waited_ms += (double)(jpt_counter() - began) * 1000.0 / (double)jpt_counter_frequency();
}

void lx_replay_stop(void) {
    if (!R.thread) return;
    lx_replay_wait();
    __atomic_store_n(&R.quit, 1, __ATOMIC_RELEASE);
    jpt_event_set(R.work);
    jpt_thread_destroy(R.thread);
    R.thread = NULL;
}

void lx_replay_stats(lx_replay_stats_t* out) {
    lx_replay_wait();
    *out = R.stats;
}

/* ---- the waiting table: queries pass through to `real`; these change the renderer ---- */

static int w_begin(uint32_t w, uint32_t h) { return lx_replay_wait(), R.real->begin(w, h); }
static uint64_t w_texture_create(const jpt_render_tex_desc_t* d, const void* p) { return lx_replay_wait(), R.real->texture_create(d, p); }
static int w_texture_update(uint64_t id, const jpt_render_tex_desc_t* d, const void* p, const jpt_render_rect_t* r) {
    return lx_replay_wait(), R.real->texture_update(id, d, p, r);
}
static void w_texture_destroy(uint64_t id) { lx_replay_wait(), R.real->texture_destroy(id); }
static void w_scissor(int on, int32_t x, int32_t y, uint32_t w, uint32_t h) { lx_replay_wait(), R.real->scissor(on, x, y, w, h); }
static int w_draw(const jpt_render_state_t* s, int prim, const jpt_render_vertex_t* v, uint32_t n, const uint16_t* ix, uint32_t nix) {
    return lx_replay_wait(), R.real->draw(s, prim, v, n, ix, nix);
}
static void w_clear(int color, uint32_t argb, int depth, float z) { lx_replay_wait(), R.real->clear(color, argb, depth, z); }
static void w_select_waves(uint32_t slot) { lx_replay_wait(), R.real->select_waves(slot); }
static void w_water_params(float strength, float rhw, const float bounds[4], const float* waves, uint32_t w, uint32_t h) {
    lx_replay_wait(), R.real->water_params(strength, rhw, bounds, waves, w, h);
}
static void w_sky_params(const float sky[5]) { lx_replay_wait(), R.real->sky_params(sky); }
static void w_ao_params(int level, float tan_half, int gameplay) { lx_replay_wait(), R.real->ao_params(level, tan_half, gameplay); }
static int w_read_scene(const jpt_render_rect_t* box, uint32_t w, uint32_t h, uint16_t* out, size_t pitch) {
    return lx_replay_wait(), R.real->read_scene(box, w, h, out, pitch);
}
static int w_read_last(uint16_t* out, uint32_t w, uint32_t h, size_t pitch) { return lx_replay_wait(), R.real->read_last(out, w, h, pitch); }
static int w_overlay(const uint32_t* bgra, size_t pitch, const jpt_render_rect_t* box, uint32_t w, uint32_t h, int opaque) {
    return lx_replay_wait(), R.real->overlay(bgra, pitch, box, w, h, opaque);
}
static gpu_polygon_status_t w_polygon_prepare(const gpu_texture_polygon_t* p) {
    return lx_replay_wait(), R.real->texture_polygon_prepare(p);
}
static int w_polygon(const gpu_texture_polygon_t* p) { return lx_replay_wait(), R.real->texture_polygon(p); }
static int w_draw_guest(const jpt_render_state_t* s, int prim, uint32_t fvf, const void* v, uint32_t n, const uint16_t* ix, uint32_t nix) {
    return lx_replay_wait(), R.real->draw_guest(s, prim, fvf, v, n, ix, nix);
}
static int w_draw_tl(const jpt_render_state_t* s, int prim, const jpt_render_vertex_t* v, uint32_t n, const uint16_t* ix, uint32_t nix,
                     float sx, float sy) {
    return lx_replay_wait(), R.real->draw_tl(s, prim, v, n, ix, nix, sx, sy);
}
static void w_shade_materials(const uint32_t (*materials)[4], uint32_t count) { lx_replay_wait(), R.real->shade_materials(materials, count); }
static void w_shade_fog(const float* tables, const float* params, uint32_t count) { lx_replay_wait(), R.real->shade_fog(tables, params, count); }
static int w_terrain_mesh(const jpt_terrain_mesh_t* m) { return lx_replay_wait(), R.real->terrain_mesh(m); }
static int w_terrain_draw(const jpt_render_state_t* s, const jpt_terrain_draw_t* d) { return lx_replay_wait(), R.real->terrain_draw(s, d); }
static int w_mesh_draw(const jpt_render_state_t* s, const jpt_mesh_gpu_store_t* m, const jpt_mesh_gpu_draw_t* d) {
    return lx_replay_wait(), R.real->mesh_draw(s, m, d);
}

static int w_overlay_depth(const uint32_t* packed, size_t pitch, const jpt_render_rect_t* box, uint32_t w, uint32_t h) {
    return lx_replay_wait(), R.real->overlay_depth(packed, pitch, box, w, h);
}

void lx_replay_enable(int on) {
    if (on == 0) lx_replay_stop();
    R.wanted = on < 0 ? 0 : on ? 2 : 1;
}

static int wanted(void) {
    if (!R.wanted) {
        const char* v = getenv("JPT_REPLAY_THREAD");
        R.wanted = v && v[0] == '0' ? 1 : 2;
    }
    return R.wanted == 2;
}

int lx_replay_requested(void) { return wanted(); }

const lx_gpu_ops_t* lx_replay_wrap(const lx_gpu_ops_t* real) {
    lx_replay_wait();
    if (!real || !wanted() || (!real->draw_guest && !real->draw_tl) || !started()) return real;
    R.real = real;
    R.ops = *real;
#define WAITS(field, fn) \
    if (real->field) R.ops.field = fn
    WAITS(begin, w_begin);
    WAITS(texture_create, w_texture_create);
    WAITS(texture_update, w_texture_update);
    WAITS(texture_destroy, w_texture_destroy);
    WAITS(scissor, w_scissor);
    WAITS(draw, w_draw);
    WAITS(clear, w_clear);
    WAITS(select_waves, w_select_waves);
    WAITS(water_params, w_water_params);
    WAITS(sky_params, w_sky_params);
    WAITS(ao_params, w_ao_params);
    WAITS(read_scene, w_read_scene);
    WAITS(read_last, w_read_last);
    WAITS(overlay, w_overlay);
    WAITS(texture_polygon_prepare, w_polygon_prepare);
    WAITS(texture_polygon, w_polygon);
    WAITS(draw_guest, w_draw_guest);
    WAITS(draw_tl, w_draw_tl);
    WAITS(shade_materials, w_shade_materials);
    WAITS(shade_fog, w_shade_fog);
    WAITS(terrain_mesh, w_terrain_mesh);
    WAITS(terrain_draw, w_terrain_draw);
    WAITS(mesh_draw, w_mesh_draw);
    WAITS(overlay_depth, w_overlay_depth);
#undef WAITS
    return &R.ops;
}

const lx_gpu_ops_t* lx_replay_real(const lx_gpu_ops_t* gpu) { return gpu == &R.ops && R.thread ? R.real : NULL; }
