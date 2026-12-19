/* The render target, the textures and the draws of the guest's Direct3D device. The target is hybrid, as in the Windows host
 * (target_sync.h): the game rasterises some polygons and all text into its own 16-bit copy, and only what it wrote reaches the GPU. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ce_effects.h"
#include "ddraw/target_sync.h"
#include "ddraw/texture_park.h"
#include "guest_memory.h"
#include "guest_thunks.h"
#include "jpt_render_seam.h"
#include "jpt_texhw.h"
#include "linux_d3d_internal.h"
#include "linux_ddraw.h"
#include "linux_log.h"
#include "linux_replay.h"
#include "perf_sections.h"
#include "sky_layers.h"
#include "texture_gpu_policy.h"
#include "frame_metrics.h"
#include "jpt_render_queue.h"
#include "resource_workers.h"
#include "vertex_shade.h"

#define TARGETS 4
#define COPY_BUFFERS 3
#define SHAPES 1024u
#define DDSCAPS_TEXTURE 0x1000u
#define BLEND_SRCALPHA 5u
#define BLEND_INVSRCALPHA 6u
#define PALETTE_ENTRIES 256u
#define BLEND_ZERO 1u
#define BLEND_ONE 2u
#define COMPARE_GREATER 5u
#define MODULATE_ALPHA 4u
#define SHADE_GOURAUD 2u
#define FILL_SOLID 3u
#define CULL_NONE 1u
#define ADDRESS_WRAP 1u
#define ADDRESS_CLAMP 3u

typedef struct {
    lx_device_t* device;
    int slot;
    uint32_t w, h;
    tsync_t sync;
    uint16_t* reference;
    uint32_t* scratch;
    d3dt_dirty_t dirty;
    int inert_lock, ao_scene;
    /* lazy: only the tiles in fresh were captured; the CPU copy elsewhere is neither compared nor uploaded */
    int lazy;
    tsync_tiles_t fresh;
    /* Tiles already holding TSYNC_UNWRITTEN: in the reference, and in each CPU buffer a Flip may bring back. */
    tsync_marks_t reference_marks;
    struct {
        const uint8_t* bits;
        tsync_marks_t marks;
    } copies[COPY_BUFFERS];
    unsigned copy_turn;
    /* The software polygons behind the pixels not yet composited, in order; lost: more than the list holds. */
    tsync_shape_t* shapes;
    unsigned shape_count, shapes_tested;
    int shapes_lost;
} target_t;

typedef struct {
    uint64_t id;
    uint32_t w, h, key_low, key_high, palette_sum;
    int format, keyed, dynamic, stale;
    unsigned levels, generation;
    d3dt_upload_history_t history;
    d3dt_rect_t dirty;
    int override_id;
    unsigned batched;
} texture_t;

static target_t s_targets[TARGETS];
static texture_t s_textures[LX_DDRAW_OBJECTS];
static uint64_t s_overrides[JPT_TEXHW_FILES_MAX][JPT_TEXHW_CLASSES];
static lx_d3d_stats_t s_stats;
static unsigned s_generation;
static tpark_t s_park;
static int s_park_ready;
static int s_front_from_gpu = -1;
static int s_sky_on, s_ao_level, s_water_on = 1;
static int s_early_cutout;
static int s_sky_drawing, s_sky_usable, s_sky_layers, s_water_lock;
static float s_sky[5];
static int (*s_scene_shown)(void);
static float (*s_tan_half_height)(void);
static uint32_t (*s_lock_caller)(void);
static int (*s_text_drawing)(void);
static int (*s_blt_writes_only)(void);

static struct {
    int pending, reads, captured;
    d3dt_rect_t box;
    tsync_shape_t shape;
    target_t* target;
    d3dt_dirty_t dirty;
    tsync_tiles_t tiles;
} s_polys;
static target_t* s_gpu_polygon_target;
static target_t* s_text_target;
static int s_capture_text;
/* The last clear of both colour and depth over one rectangle: what the game starts a frame with, after each Flip. */
static struct {
    int slot, held;
    int32_t rect[4];
    uint32_t color;
    float z;
} s_frame_clear;

static struct {
    int drawn; /* slot of the water texture, -1 for none */
    unsigned serial, used;
} s_waves[LX_GPU_WAVE_SLOTS];
static unsigned s_wave_clock;

typedef struct {
    void* p;
    size_t cap;
} buffer_t;
static buffer_t s_vertex_buf, s_texel_buf, s_wave_buf, s_read_buf, s_code_buf;

static void* grow(buffer_t* b, size_t bytes) {
    if (bytes > b->cap) {
        void* p = realloc(b->p, bytes);
        if (!p) return NULL;
        b->p = p;
        b->cap = bytes;
    }
    return b->p;
}

lx_d3d_stats_t* lx_target_stats(void) { return &s_stats; }

static void forget_waves(void) {
    memset(s_waves, 0, sizeof s_waves);
    for (unsigned i = 0; i < LX_GPU_WAVE_SLOTS; i++) s_waves[i].drawn = -1;
    s_wave_clock = 0;
}

static void free_target(target_t* t) {
    free(t->reference);
    free(t->scratch);
    free(t->shapes);
    memset(t, 0, sizeof *t);
}

static float s_scene_view[4], s_scene_frame[4];
static void flush_draws_for(lx_batch_flush_t why);
static void flush_for_surface(int slot, lx_batch_flush_t why);
static void batch_drop(void);

/* The largest depth-tested viewport of the last frame, as a fraction of the target: the 3D view the compass sits in. */
int lx_d3d_scene_view(float out[4]) {
    if (s_scene_frame[2] > 0.0f) {
        memcpy(s_scene_view, s_scene_frame, sizeof s_scene_view);
        memset(s_scene_frame, 0, sizeof s_scene_frame);
    }
    memcpy(out, s_scene_view, sizeof s_scene_view);
    return s_scene_view[2] > 0.0f && s_scene_view[3] > 0.0f;
}

static void note_scene_view(const int32_t vp[4], uint32_t rt_w, uint32_t rt_h) {
    const float w = (float)(vp[2] - vp[0]) / (float)rt_w, h = (float)(vp[3] - vp[1]) / (float)rt_h;
    if (w * h <= s_scene_frame[2] * s_scene_frame[3]) return;
    s_scene_frame[0] = (float)vp[0] / (float)rt_w;
    s_scene_frame[1] = (float)vp[1] / (float)rt_h;
    s_scene_frame[2] = w;
    s_scene_frame[3] = h;
}

void lx_target_reset(void) {
    batch_drop();
    memset(s_scene_view, 0, sizeof s_scene_view);
    memset(s_scene_frame, 0, sizeof s_scene_frame);
    for (int i = 0; i < TARGETS; i++)
        if (s_targets[i].device) free_target(&s_targets[i]);
    memset(s_textures, 0, sizeof s_textures);
    memset(&s_stats, 0, sizeof s_stats);
    s_park_ready = 0;
    memset(&s_polys, 0, sizeof s_polys);
    s_gpu_polygon_target = NULL;
    s_text_target = NULL;
    s_capture_text = 0;
    memset(&s_frame_clear, 0, sizeof s_frame_clear);
    forget_waves();
    s_front_from_gpu = -1;
    s_sky_drawing = s_sky_layers = s_water_lock = 0;
    s_generation = lx_d3d_gpu() ? lx_d3d_gpu()->generation() : 0;
    fx_water_reset();
}

void lx_d3d_configure_effects(int water_refraction, int enhanced_sky, int ao_level) {
    flush_draws_for(LX_BATCH_FLUSH_RENDERER);
    s_water_on = water_refraction != 0;
    s_sky_on = enhanced_sky != 0;
    s_ao_level = ao_level;
    lx_log("video", "water refraction: %s, enhanced sky: %s (Vulkan)", s_water_on ? "on" : "off", s_sky_on ? "on" : "off");
}

int lx_d3d_water_enabled(void) { return s_water_on; }

void lx_d3d_set_view(int (*scene_shown)(void), float (*tan_half_height)(void)) {
    s_scene_shown = scene_shown;
    s_tan_half_height = tan_half_height;
}

void lx_d3d_set_lock_caller(uint32_t (*caller)(void)) { s_lock_caller = caller; }
void lx_d3d_set_text_drawing(int (*drawing)(void)) { s_text_drawing = drawing; }
void lx_d3d_set_blt_writes_only(int (*writes_only)(void)) { s_blt_writes_only = writes_only; }

void lx_d3d_sky_begin(const float sky[5]) {
    memcpy(s_sky, sky, sizeof s_sky);
    s_sky_usable = fx_sky_usable(sky[3], sky[4], sky[2]);
    s_sky_drawing = 1;
}

void lx_d3d_sky_end(void) { s_sky_drawing = 0; }
void lx_d3d_water_row(void) { s_water_lock = 1; }

static target_t* target_of(int slot) {
    for (int i = 0; i < TARGETS; i++)
        if (s_targets[i].device && s_targets[i].slot == slot) return &s_targets[i];
    return NULL;
}

/* A renderer created again holds none of the textures and an empty target. */
static void forget_all_marks(target_t* t) {
    tsync_marks_forget(&t->reference_marks, NULL);
    for (unsigned k = 0; k < COPY_BUFFERS; k++) tsync_marks_forget(&t->copies[k].marks, NULL);
}

static void follow_generation(const lx_gpu_ops_t* gpu) {
    unsigned now = gpu->generation();
    if (now == s_generation) return;
    s_generation = now;
    if (s_park_ready) tpark_forget(&s_park, now);
    memset(s_overrides, 0, sizeof s_overrides);
    for (int i = 0; i < LX_DDRAW_OBJECTS; i++) {
        s_textures[i].id = 0;
        s_textures[i].stale = 1;
    }
    for (int i = 0; i < TARGETS; i++)
        if (s_targets[i].device) {
            tsync_gpu_gone(&s_targets[i].sync);
            forget_all_marks(&s_targets[i]);
        }
    forget_waves();
    s_front_from_gpu = -1;
}

static const lx_gpu_ops_t* begin(const target_t* t) {
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    if (!gpu || !gpu->begin(t->w, t->h)) return NULL;
    follow_generation(gpu);
    return gpu;
}

/* ---- the hybrid picture ---- */

static d3dt_rect_t whole(const target_t* t) {
    d3dt_rect_t r = { 0, 0, (long)t->w, (long)t->h };
    return r;
}

static int copy_of(const target_t* t, lx_surface_view_t* v) {
    return lx_ddraw_surface_view(t->slot, v) && v->bits && v->bytes == 2 && v->width == t->w && v->height == t->h;
}

static d3dt_rect_t clipped(const target_t* t, const d3dt_rect_t* r) {
    d3dt_rect_t c = *r;
    if (c.left < 0) c.left = 0;
    if (c.top < 0) c.top = 0;
    if (c.right > (long)t->w) c.right = (long)t->w;
    if (c.bottom > (long)t->h) c.bottom = (long)t->h;
    return c;
}

/* The marks of the CPU buffer the surface holds now: a Flip exchanges the buffers of its chain. */
static tsync_marks_t* copy_marks(target_t* t, const uint8_t* bits) {
    unsigned spare = COPY_BUFFERS;
    for (unsigned i = 0; i < COPY_BUFFERS; i++) {
        if (t->copies[i].bits == bits) return &t->copies[i].marks;
        if (!t->copies[i].bits && spare == COPY_BUFFERS) spare = i;
    }
    if (spare == COPY_BUFFERS) spare = t->copy_turn++ % COPY_BUFFERS;
    t->copies[spare].bits = bits;
    tsync_marks_reset(&t->copies[spare].marks, t->w, t->h);
    return &t->copies[spare].marks;
}

/* Pixels at bits were written where no target saw it (a front buffer, a surface freed or written without a renderer). */
static void forget_copy(const uint8_t* bits) {
    if (!bits) return;
    for (int i = 0; i < TARGETS; i++)
        for (unsigned k = 0; k < COPY_BUFFERS; k++)
            if (s_targets[i].device && s_targets[i].copies[k].bits == bits) tsync_marks_forget(&s_targets[i].copies[k].marks, NULL);
}

static void forget_written(target_t* t, const d3dt_rect_t* r) {
    lx_surface_view_t v;
    if (copy_of(t, &v)) tsync_marks_forget(copy_marks(t, v.bits), r);
}

static void forget_both(target_t* t, const lx_surface_view_t* v, const d3dt_rect_t* r) {
    tsync_marks_forget(copy_marks(t, v->bits), r);
    tsync_marks_forget(&t->reference_marks, r);
}

#define SCAN_BAND_PIXELS (256u * 1024u)
#define SCAN_BANDS 4

typedef struct {
    uint8_t* bits;
    long pitch;
    target_t* t;
    tsync_marks_t* copy_marks;
    d3dt_rect_t region;
    uint64_t written[2];
} fill_band_t;

static void fill_band(void* ctx) {
    fill_band_t* b = (fill_band_t*)ctx;
    tsync_capture_fill(b->bits, b->pitch, b->t->reference, b->t->w, &b->region, b->copy_marks, &b->t->reference_marks, b->written);
}

/* A large capture is filled in tile-row bands on the resource workers, the calling thread taking the first: the bands
 * share no pixel and no byte of either mark map (tsync_tile_bands). */
static void capture_fill(target_t* t, const lx_surface_view_t* v, const d3dt_rect_t* r, uint64_t written[2]) {
    jpt_worker_pool_t* pool = rw_pool();
    tsync_marks_t* marks = copy_marks(t, v->bits);
    const uint64_t pixels = (uint64_t)(r->right - r->left) * (uint64_t)(r->bottom - r->top);
    d3dt_rect_t rects[SCAN_BANDS];
    fill_band_t bands[SCAN_BANDS];
    jpt_wp_job_t* jobs[SCAN_BANDS] = { NULL };
    unsigned n = 0;
    if (pool && pixels >= 2u * SCAN_BAND_PIXELS)
        n = tsync_tile_bands(r, pixels / SCAN_BAND_PIXELS < SCAN_BANDS ? (unsigned)(pixels / SCAN_BAND_PIXELS) : SCAN_BANDS, rects);
    if (n < 2) {
        tsync_capture_fill(v->bits, v->pitch, t->reference, t->w, r, marks, &t->reference_marks, written);
        return;
    }
    for (unsigned i = 0; i < n; i++) {
        bands[i].bits = v->bits;
        bands[i].pitch = v->pitch;
        bands[i].t = t;
        bands[i].copy_marks = marks;
        bands[i].region = rects[i];
        bands[i].written[0] = bands[i].written[1] = 0;
        if (i) jobs[i] = jpt_wp_submit(pool, 0, fill_band, &bands[i]);
    }
    fill_band(&bands[0]);
    written[0] = bands[0].written[0], written[1] = bands[0].written[1];
    for (unsigned i = 1; i < n; i++) {
        if (jobs[i]) {
            jpt_wp_wait(pool, jobs[i]);
            jpt_wp_release(pool, jobs[i]);
        } else {
            fill_band(&bands[i]);
        }
        written[0] += bands[i].written[0], written[1] += bands[i].written[1];
    }
    fm_count(FM_TARGET_PARALLEL_FILLS, 1);
}

static void fill_copy(target_t* t, const d3dt_rect_t* r, uint16_t value) {
    lx_surface_view_t v;
    uint64_t written[2], area, set;
    if (!copy_of(t, &v) || d3dt_rect_empty(r)) return;
    area = (uint64_t)(r->right - r->left) * (uint64_t)(r->bottom - r->top);
    if (value != TSYNC_UNWRITTEN) {
        tsync_fill(v.bits, v.pitch, t->reference, t->w, r, value);
        forget_both(t, &v, r);
        fm_count(FM_TARGET_FILLED_PIXELS, area);
        return;
    }
    capture_fill(t, &v, r, written);
    set = (written[0] + written[1]) / 2u;
    fm_count(FM_TARGET_FILLED_PIXELS, set);
    if (area > set) fm_count(FM_TARGET_FILL_SKIPPED_PIXELS, area - set);
}

static void capture_tiles(void* context, const d3dt_rect_t* r) { fill_copy((target_t*)context, r, TSYNC_UNWRITTEN); }

static void mark_fresh(void* context, const d3dt_rect_t* r) {
    (void)context;
    (void)r;
}

/* Tiles of r not captured since the lazy capture began become captured. */
static void claim_fresh(target_t* t, const d3dt_rect_t* r) {
    if (t->lazy) tsync_tiles_claim(&t->fresh, r, capture_tiles, t);
}

static void start_lazy_capture(target_t* t) {
    d3dt_rect_t all = whole(t);
    t->lazy = tsync_tiles_reset(&t->fresh, t->w, t->h);
    if (!t->lazy) fill_copy(t, &all, TSYNC_UNWRITTEN);
}

static void capture_polygon_tiles(void* context, const d3dt_rect_t* r) {
    target_t* t = (target_t*)context;
    fill_copy(t, r, TSYNC_UNWRITTEN);
    if (t->lazy) tsync_tiles_claim(&t->fresh, r, mark_fresh, NULL);
}

static jpt_render_rect_t as_rect(const d3dt_rect_t* r) {
    jpt_render_rect_t out = { (int32_t)r->left, (int32_t)r->top, (uint32_t)(r->right - r->left), (uint32_t)(r->bottom - r->top) };
    return out;
}

/* The renderer times its own GPU copies and waits; these time only what the target does with the pixels on the CPU. */
static double ms_since(int64_t start) { return (double)(jpt_rq_now_ns() - start) / 1e6; }

static void sync_readback(target_t* t) {
    const lx_gpu_ops_t* gpu = begin(t);
    lx_surface_view_t v;
    d3dt_rect_t all = whole(t);
    jpt_render_rect_t rect = as_rect(&all);
    uint16_t* pixels;
    int64_t start;
    if (!gpu || !copy_of(t, &v)) return;
    pixels = (uint16_t*)grow(&s_read_buf, (size_t)t->w * t->h * 2u);
    if (!pixels || !gpu->read_scene(&rect, t->w, t->h, pixels, t->w)) return;
    start = jpt_rq_now_ns();
    t->lazy = 0;
    for (uint32_t y = 0; y < t->h; y++) memcpy(v.bits + (size_t)y * (size_t)v.pitch, pixels + (size_t)y * t->w, (size_t)t->w * 2u);
    memcpy(t->reference, pixels, (size_t)t->w * t->h * 2u);
    forget_both(t, &v, NULL);
    fm_time(FM_T_READBACK, ms_since(start));
    s_stats.readbacks++;
}

/* A polygon that reads what is under it takes its box from the GPU; what the CPU wrote there stays. */
static void sync_readback_box(target_t* t, const d3dt_rect_t* r) {
    const lx_gpu_ops_t* gpu = begin(t);
    lx_surface_view_t v;
    jpt_render_rect_t rect;
    uint16_t* pixels;
    int64_t start;
    if (!gpu || d3dt_rect_empty(r) || !copy_of(t, &v)) return;
    rect = as_rect(r);
    pixels = (uint16_t*)grow(&s_read_buf, (size_t)rect.w * rect.h * 2u);
    if (!pixels || !gpu->read_scene(&rect, t->w, t->h, pixels, rect.w)) return;
    start = jpt_rq_now_ns();
    tsync_fill_unwritten(v.bits, v.pitch, t->reference, t->w, r, pixels, rect.w);
    forget_both(t, &v, r);
    fm_time(FM_T_READBACK, ms_since(start));
    s_stats.readbacks++;
}

typedef struct {
    const target_t* t;
    const lx_surface_view_t* v;
    const tsync_tiles_t* fresh;
    d3dt_rect_t region, box;
    int changed;
} scan_band_t;

static void scan_band(void* ctx) {
    scan_band_t* b = (scan_band_t*)ctx;
    b->changed = tsync_changed_box_marked(b->v->bits, b->v->pitch, b->t->reference, b->t->w, &b->region, b->fresh,
                                          &b->t->reference_marks, &b->box);
}

/* A large region is compared in row bands on the resource workers, the calling thread taking the first band and any no
 * worker started; the bands' boxes bound the same pixels the whole region's would. */
static int changed_box(const target_t* t, const lx_surface_view_t* v, const d3dt_rect_t* region, const tsync_tiles_t* fresh,
                       d3dt_rect_t* box) {
    jpt_worker_pool_t* pool = rw_pool();
    const long height = region->bottom - region->top;
    const uint64_t pixels = (uint64_t)(region->right - region->left) * (uint64_t)(height > 0 ? height : 0);
    scan_band_t bands[SCAN_BANDS];
    jpt_wp_job_t* jobs[SCAN_BANDS] = { NULL };
    unsigned n;
    long rows;
    int changed = 0;
    if (!pool || pixels < 2u * SCAN_BAND_PIXELS)
        return tsync_changed_box_marked(v->bits, v->pitch, t->reference, t->w, region, fresh, &t->reference_marks, box);
    n = pixels / SCAN_BAND_PIXELS < SCAN_BANDS ? (unsigned)(pixels / SCAN_BAND_PIXELS) : SCAN_BANDS;
    rows = (height + (long)n - 1) / (long)n;
    for (unsigned i = 0; i < n; i++) {
        bands[i].t = t;
        bands[i].v = v;
        bands[i].fresh = fresh;
        bands[i].region = *region;
        bands[i].region.top = region->top + (long)i * rows;
        bands[i].region.bottom = bands[i].region.top + rows < region->bottom ? bands[i].region.top + rows : region->bottom;
        bands[i].changed = 0;
        if (i && bands[i].region.bottom > bands[i].region.top) jobs[i] = jpt_wp_submit(pool, 0, scan_band, &bands[i]);
    }
    scan_band(&bands[0]);
    for (unsigned i = 1; i < n; i++) {
        if (jobs[i]) {
            jpt_wp_wait(pool, jobs[i]);
            jpt_wp_release(pool, jobs[i]);
        } else if (bands[i].region.bottom > bands[i].region.top) {
            scan_band(&bands[i]);
        }
    }
    fm_count(FM_TARGET_PARALLEL_SCANS, 1);
    for (unsigned i = 0; i < n; i++) {
        if (!bands[i].changed) continue;
        if (!changed) {
            *box = bands[i].box;
            changed = 1;
            continue;
        }
        if (bands[i].box.left < box->left) box->left = bands[i].box.left;
        if (bands[i].box.top < box->top) box->top = bands[i].box.top;
        if (bands[i].box.right > box->right) box->right = bands[i].box.right;
        if (bands[i].box.bottom > box->bottom) box->bottom = bands[i].box.bottom;
    }
    return changed;
}

static void forget_shapes(target_t* t) {
    t->shape_count = t->shapes_tested = 0;
    t->shapes_lost = 0;
}

static void forget_dirty(target_t* t) {
    memset(&t->dirty, 0, sizeof t->dirty);
    forget_shapes(t);
}

static void add_shape(target_t* t, const tsync_shape_t* shape) {
    if (d3dt_rect_empty(&shape->box) || !lx_d3d_polygon_depth()) return;
    if (!t->shapes) t->shapes = (tsync_shape_t*)malloc(SHAPES * sizeof *t->shapes);
    if (!t->shapes || t->shape_count == SHAPES) {
        t->shapes_lost = 1;
        return;
    }
    t->shapes[t->shape_count++] = *shape;
    t->shapes_tested += shape->count != 0;
}

/* The box's texels, already in t->scratch, drawn against the scene's depth; 0 leaves them to the plain overlay. */
static int composite_depth(target_t* t, const lx_gpu_ops_t* gpu, const d3dt_rect_t* box, const jpt_render_rect_t* rect) {
    const size_t texels = (size_t)rect->w * rect->h;
    uint16_t* codes;
    if (!gpu->overlay_depth || !t->shapes_tested || t->shapes_lost) return 0;
    codes = (uint16_t*)grow(&s_code_buf, texels * sizeof *codes);
    if (!codes) return 0;
    tsync_shape_codes(codes, box, t->shapes, t->shape_count);
    tsync_depth_pack(t->scratch, codes, texels);
    if (gpu->overlay_depth(t->scratch, rect->w, rect, t->w, t->h)) return 1;
    tsync_depth_unpack(t->scratch, texels);
    return 0;
}

static void composite_region(target_t* t, const lx_gpu_ops_t* gpu, const lx_surface_view_t* v, const d3dt_rect_t* written) {
    d3dt_rect_t region = d3dt_rect_empty(written) ? whole(t) : clipped(t, written), box, apron;
    const tsync_tiles_t* fresh = t->lazy ? &t->fresh : NULL;
    tsync_counts_t counts = { 0, 0 };
    jpt_render_rect_t rect;
    const int64_t start = jpt_rq_now_ns();
    int changed;
    if (fresh) region = tsync_tiles_clip(fresh, &region);
    fm_count(FM_TARGET_SCANNED_PIXELS, (uint64_t)(region.right - region.left) * (uint64_t)(region.bottom - region.top));
    changed = changed_box(t, v, &region, fresh, &box);
    if (!changed) {
        tsync_marks_compared(copy_marks(t, v->bits), &t->reference_marks, &region, fresh, NULL);
        fm_time(FM_T_COMPOSITE, ms_since(start));
        return;
    }
    apron = d3dt_overlay_upload_rect(&box, t->w, t->h);
    rect = as_rect(&apron);
    tsync_overlay_box_in(v->bits, v->pitch, t->reference, t->w, &apron, fresh, t->scratch, &counts);
    tsync_marks_compared(copy_marks(t, v->bits), &t->reference_marks, &region, fresh, &apron);
    fm_time(FM_T_COMPOSITE, ms_since(start));
    if (!composite_depth(t, gpu, &apron, &rect)) gpu->overlay(t->scratch, rect.w, &rect, t->w, t->h, 0);
    s_stats.composites++;
}

static void sync_composite(target_t* t) {
    const d3dt_dirty_t written = t->dirty;
    const d3dt_rect_t none = { 0, 0, 0, 0 };
    const lx_gpu_ops_t* gpu = begin(t);
    lx_surface_view_t v;
    memset(&t->dirty, 0, sizeof t->dirty);
    if (gpu && copy_of(t, &v)) {
        if (!written.n) composite_region(t, gpu, &v, &none);
        for (unsigned i = 0; i < written.n; i++) composite_region(t, gpu, &v, &written.r[i]);
    }
    forget_shapes(t);
}

static void sync_upload(target_t* t) {
    const lx_gpu_ops_t* gpu = begin(t);
    lx_surface_view_t v;
    d3dt_rect_t all = whole(t);
    jpt_render_rect_t rect = as_rect(&all);
    int64_t start;
    forget_shapes(t);
    if (!gpu || !copy_of(t, &v)) return;
    start = jpt_rq_now_ns();
    t->lazy = 0;
    for (uint32_t y = 0; y < t->h; y++) {
        const uint16_t* row = (const uint16_t*)(const void*)(v.bits + (size_t)y * (size_t)v.pitch);
        uint32_t* out = t->scratch + (size_t)y * t->w;
        for (uint32_t x = 0; x < t->w; x++) out[x] = d3dt_rgb565_to_bgra(row[x]);
        memcpy(t->reference + (size_t)y * t->w, row, (size_t)t->w * 2u);
    }
    tsync_marks_compared(copy_marks(t, v.bits), &t->reference_marks, &all, NULL, &all);
    fm_time(FM_T_COMPOSITE, ms_since(start));
    gpu->overlay(t->scratch, t->w, &rect, t->w, t->h, 1);
    s_stats.uploads++;
}

static int front_of(const target_t* t, lx_surface_view_t* back, lx_surface_view_t* front) {
    return copy_of(t, back) && back->root >= 0 && lx_ddraw_surface_view(back->root, front) && front->bits && front->bytes == 2 &&
           front->width == t->w && front->height == t->h;
}

static void sync_copy_front(target_t* t) {
    lx_surface_view_t v, front;
    if (!front_of(t, &v, &front)) return;
    t->lazy = 0;
    for (uint32_t y = 0; y < t->h; y++) {
        const uint8_t* in = front.bits + (size_t)y * (size_t)front.pitch;
        memcpy(v.bits + (size_t)y * (size_t)v.pitch, in, (size_t)t->w * 2u);
        memcpy(t->reference + (size_t)y * t->w, in, (size_t)t->w * 2u);
    }
    forget_both(t, &v, NULL);
}

static void apply(target_t* t, unsigned acts, const d3dt_rect_t* region) {
    d3dt_rect_t all = whole(t), r = all;
    if (acts & TSYNC_COMPOSITE) sync_composite(t);
    if (acts & TSYNC_UPLOAD) sync_upload(t);
    if (acts & TSYNC_READBACK) sync_readback(t);
    if (acts & TSYNC_COPY_FRONT) sync_copy_front(t);
    if (acts & TSYNC_SYNTHESIZE) {
        fill_copy(t, &all, t->sync.color);
        t->lazy = 0;
    }
    if (acts & (TSYNC_CAPTURE | TSYNC_CAPTURE_ALL)) {
        if (s_capture_text && tsync_tiles_reset(&t->fresh, t->w, t->h)) {
            /* Only GDI draws under the text overlay's DC, and each announces its box first (lx_d3d_text_box). */
            t->lazy = 1;
            s_text_target = t;
            return;
        }
        if (!(acts & TSYNC_CAPTURE_ALL) && region) r = clipped(t, region);
        if (acts & TSYNC_CAPTURE_ALL) t->lazy = 0;
        claim_fresh(t, &r);
        fill_copy(t, &r, TSYNC_UNWRITTEN);
    }
}

static void check_front(target_t* t) {
    lx_surface_view_t v, front;
    if (t->sync.front_mirror && !front_of(t, &v, &front)) tsync_front_changed(&t->sync);
}

static void gpu_write(target_t* t) { apply(t, tsync_gpu_draw(&t->sync), NULL); }

static d3dt_rect_t clip_to_lock(const lx_surface_view_t* v, d3dt_rect_t box) {
    if (box.left < v->lock_rect[0]) box.left = v->lock_rect[0];
    if (box.top < v->lock_rect[1]) box.top = v->lock_rect[1];
    if (box.right > v->lock_rect[2]) box.right = v->lock_rect[2];
    if (box.bottom > v->lock_rect[3]) box.bottom = v->lock_rect[3];
    if (box.right < box.left) box.right = box.left;
    if (box.bottom < box.top) box.bottom = box.top;
    return box;
}

static void add_polygon(target_t* t, const d3dt_rect_t* box, int reads) {
    d3dt_dirty_add(&s_polys.dirty, box);
    s_stats.cpu_polygons++;
    if (d3dt_rect_empty(box)) return;
    s_polys.shape.box = *box;
    add_shape(t, &s_polys.shape);
    if (s_polys.captured) {
        tsync_tiles_claim(&s_polys.tiles, box, capture_polygon_tiles, t);
        if (reads) sync_readback_box(t, box);
    }
    /* The game's raster clips to its box: a run of polygons writes nowhere else in the Lock. */
    forget_written(t, box);
}

static void begin_polygon_run(target_t* t) {
    unsigned acts;
    check_front(t);
    acts = tsync_cpu_access(&t->sync, TSYNC_ACCESS_NO_READ);
    apply(t, acts & ~(unsigned)(TSYNC_CAPTURE | TSYNC_CAPTURE_ALL), NULL);
    s_polys.target = t;
    s_polys.captured = !(t->sync.valid & TSYNC_CPU);
    memset(&s_polys.dirty, 0, sizeof s_polys.dirty);
    if (!s_polys.captured) return;
    if (!tsync_tiles_reset(&s_polys.tiles, t->w, t->h)) {
        d3dt_rect_t all = whole(t);
        fill_copy(t, &all, TSYNC_UNWRITTEN);
        t->lazy = 0;
        tsync_tiles_claim_all(&s_polys.tiles);
    } else if (acts & TSYNC_CAPTURE_ALL) {
        start_lazy_capture(t);
    }
}

static void polygon_lock(target_t* t, const lx_surface_view_t* v) {
    d3dt_rect_t box = clip_to_lock(v, s_polys.box);
    int reads = s_polys.reads;
    s_polys.pending = 0;
    begin_polygon_run(t);
    add_polygon(t, &box, reads);
}

static int flush_polygon_run(target_t* t) {
    const d3dt_dirty_t polygons = s_polys.dirty;
    s_polys.target = NULL;
    if (!polygons.n) return 0;
    tsync_cpu_wrote(&t->sync);
    for (unsigned i = 0; i < polygons.n; i++) d3dt_dirty_add(&t->dirty, &polygons.r[i]);
    return 1;
}

int lx_d3d_polygon_depth(void) {
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    return gpu && gpu->overlay_depth;
}

static void place_shape(const lx_polygon_shape_t* shape, float ox, float oy) {
    float x[LX_POLYGON_VERTICES] = { 0 }, y[LX_POLYGON_VERTICES] = { 0 };
    const unsigned n = shape && shape->count <= LX_POLYGON_VERTICES ? shape->count : 0;
    for (unsigned i = 0; i < n; i++) x[i] = shape->x[i] + ox, y[i] = shape->y[i] + oy;
    tsync_shape_make(&s_polys.shape, &s_polys.box, x, y, n ? shape->depth : NULL, n);
}

void lx_d3d_cpu_polygon(uint32_t surface_iface, const long raster_box[4], uint32_t origin_bytes, int reads, const lx_polygon_shape_t* shape) {
    flush_draws_for(LX_BATCH_FLUSH_CPU);
    int slot = lx_ddraw_surface_from(surface_iface);
    target_t* t = slot >= 0 ? target_of(slot) : NULL;
    lx_surface_view_t v;
    long at[4] = { raster_box[0], raster_box[1], raster_box[2], raster_box[3] };
    uint32_t caller = s_lock_caller ? s_lock_caller() : 0;
    if (!t || !copy_of(t, &v)) return;
    if (caller && !target_access_reads(CPU_ACCESS_LOCK, 0, caller, 1)) return;
    cpu_polygon_to_surface(at, origin_bytes, v.pitch);
    s_polys.box.left = at[0], s_polys.box.top = at[1], s_polys.box.right = at[2], s_polys.box.bottom = at[3];
    place_shape(shape, (float)(at[0] - raster_box[0]), (float)(at[1] - raster_box[1]));
    s_polys.reads = reads && !(jpt_active_lift() == JPT_LIFT_116 && cpu_polygon_store_only_caller(caller) >= 0);
    if (!v.locked) {
        s_polys.pending = 1;
    } else if (s_polys.target == t) {
        d3dt_rect_t box = clip_to_lock(&v, s_polys.box);
        add_polygon(t, &box, s_polys.reads);
    } else if (t->inert_lock) {
        t->inert_lock = 0;
        polygon_lock(t, &v);
    }
}

void lx_d3d_cpu_polygon_done(void) { s_polys.pending = 0; }

static int dirty_overlaps(const d3dt_dirty_t* d, const d3dt_rect_t* box) {
    for (unsigned i = 0; i < d->n; i++)
        if (d->r[i].left < box->right && box->left < d->r[i].right && d->r[i].top < box->bottom && box->top < d->r[i].bottom)
            return 1;
    return 0;
}

/* The polygon in the surface's pixels (its raster sits origin_bytes into the surface), and the pixels it covers. */
static d3dt_rect_t polygon_in_surface(const gpu_texture_polygon_t* p, int32_t pitch, gpu_texture_polygon_t* out) {
    const float ox = (float)((p->origin_bytes % (uint32_t)pitch) / 2u), oy = (float)(p->origin_bytes / (uint32_t)pitch);
    d3dt_rect_t box = { 0, 0, 0, 0 };
    *out = *p;
    out->origin_bytes = 0;
    out->plane[3][0] = p->plane[3][0] + ox;
    out->plane[3][1] = p->plane[3][1] + oy;
    for (unsigned i = 0; i < p->count; i++) {
        const float x = out->x[i] = p->x[i] + ox, y = out->y[i] = p->y[i] + oy;
        if (!i || x < box.left) box.left = (long)floorf(x);
        if (!i || y < box.top) box.top = (long)floorf(y);
        if (!i || x > box.right) box.right = (long)ceilf(x) + 1;
        if (!i || y > box.bottom) box.bottom = (long)ceilf(y) + 1;
    }
    return box;
}

static target_t* polygon_target(uint32_t surface_iface, lx_surface_view_t* v) {
    const int slot = lx_ddraw_surface_from(surface_iface);
    target_t* t = slot >= 0 ? target_of(slot) : NULL;
    return t && copy_of(t, v) && v->pitch > 0 ? t : NULL;
}

/* As the x86 renderers' texture_polygon_prepare: a surface the game holds locked keeps its run of CPU polygons, split
 * where this polygon overlaps it so the pixels written earlier reach the target first. */
gpu_polygon_status_t lx_d3d_texture_polygon_prepare(uint32_t surface_iface, const gpu_texture_polygon_t* p) {
    flush_draws_for(LX_BATCH_FLUSH_CPU);
    lx_surface_view_t v;
    target_t* t = polygon_target(surface_iface, &v);
    const lx_gpu_ops_t* gpu;
    gpu_texture_polygon_t at;
    d3dt_rect_t box;
    tgpu_run_t action;
    gpu_polygon_status_t status;
    s_gpu_polygon_target = NULL;
    if (!t) return GPU_POLYGON_NO_TARGET;
    if (p->count < 3 || p->count > sizeof p->x / sizeof p->x[0]) return GPU_POLYGON_NO_RESOURCES;
    gpu = lx_d3d_gpu();
    if (!gpu || !gpu->texture_polygon_prepare || !gpu->texture_polygon) return GPU_POLYGON_NO_TARGET;
    box = polygon_in_surface(p, v.pitch, &at);
    action = tgpu_run_action(v.locked, s_polys.target == t, t->inert_lock, s_polys.captured, dirty_overlaps(&s_polys.dirty, &box));
    if (action == TGPU_RUN_BUSY) return GPU_POLYGON_BUSY;
    if (!begin(t)) return GPU_POLYGON_NO_TARGET;
    if ((status = gpu->texture_polygon_prepare(&at)) != GPU_POLYGON_READY) return status;
    if (action == TGPU_RUN_ADOPT) t->inert_lock = 0;
    if (action != TGPU_RUN_KEEP) {
        if (action == TGPU_RUN_SPLIT) flush_polygon_run(t);
        gpu_write(t);
        if (action != TGPU_RUN_FRESH) begin_polygon_run(t);
    }
    s_gpu_polygon_target = t;
    return GPU_POLYGON_READY;
}

int lx_d3d_texture_polygon(uint32_t surface_iface, const gpu_texture_polygon_t* p) {
    flush_draws_for(LX_BATCH_FLUSH_CPU);
    lx_surface_view_t v;
    target_t* t = polygon_target(surface_iface, &v);
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    gpu_texture_polygon_t at;
    const int prepared = t && t == s_gpu_polygon_target;
    s_gpu_polygon_target = NULL;
    if (!prepared || !gpu || !gpu->texture_polygon || p->count < 3 || p->count > sizeof p->x / sizeof p->x[0]) return 0;
    polygon_in_surface(p, v.pitch, &at);
    if (!gpu->texture_polygon(&at)) return 0;
    s_stats.gpu_polygons++;
    return 1;
}

/* ---- what the DirectDraw surfaces say ---- */

static void target_access(target_t* t, cpu_access_t access, int water_lock) {
    const uint32_t caller = access == CPU_ACCESS_GETDC && s_text_drawing && s_text_drawing() ? GETDC_CALLER_TEXT_OVERLAY
                            : s_lock_caller                                                    ? s_lock_caller()
                                                                                               : 0;
    d3dt_rect_t region = whole(t);
    lx_surface_view_t v;
    int reads;
    if (!copy_of(t, &v)) return;
    if (access == CPU_ACCESS_LOCK && (water_lock || (caller && caller == LOCK_CALLER_FLUSH_BATCH))) {
        d3dt_rect_t locked = { v.lock_rect[0], v.lock_rect[1], v.lock_rect[2], v.lock_rect[3] };
        t->inert_lock = 1;
        tsync_marks_forget(copy_marks(t, v.bits), &locked);
        return;
    }
    if (access == CPU_ACCESS_LOCK && s_polys.pending) {
        polygon_lock(t, &v);
        return;
    }
    if (access == CPU_ACCESS_LOCK) {
        region.left = v.lock_rect[0], region.top = v.lock_rect[1], region.right = v.lock_rect[2], region.bottom = v.lock_rect[3];
    }
    /* Only the game's text overlay writes a DC without reading it: its fonts are aliased (game_text.c) and its glyph prompts
     * opaque. Any other DC may blend with what is under it. */
    reads = (access == CPU_ACCESS_GETDC && caller != GETDC_CALLER_TEXT_OVERLAY) || !caller
                ? access != CPU_ACCESS_BLT_DEST
                : target_access_reads(access, v.lock_flags, caller, s_blt_writes_only && s_blt_writes_only());
    check_front(t);
    s_capture_text = access == CPU_ACCESS_GETDC && caller == GETDC_CALLER_TEXT_OVERLAY;
    apply(t, tsync_cpu_access(&t->sync, reads ? TSYNC_ACCESS_READ : TSYNC_ACCESS_NO_READ), &region);
    s_capture_text = 0;
}

static void read_last_frame(int slot) {
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    lx_surface_view_t v;
    uint16_t* pixels;
    if (!gpu || target_of(slot) || !lx_ddraw_surface_view(slot, &v) || !v.bits || v.bytes != 2) return;
    pixels = (uint16_t*)grow(&s_read_buf, (size_t)v.width * v.height * 2u);
    if (!pixels || !gpu->read_last(pixels, v.width, v.height, v.width)) return;
    forget_copy(v.bits);
    for (uint32_t y = 0; y < v.height; y++)
        memcpy(v.bits + (size_t)y * (size_t)v.pitch, pixels + (size_t)y * v.width, (size_t)v.width * 2u);
    s_stats.readbacks++;
}

void lx_d3d_cpu_access(int slot, cpu_access_t access) {
    flush_for_surface(slot, LX_BATCH_FLUSH_CPU);
    target_t* t = target_of(slot);
    lx_surface_view_t v;
    int water_lock = 0;
    if ((!t || !lx_d3d_gpu()) && lx_ddraw_surface_view(slot, &v)) forget_copy(v.bits);
    if (!lx_d3d_gpu()) return;
    if (access == CPU_ACCESS_LOCK) {
        const uint32_t caller = s_lock_caller ? s_lock_caller() : 0;
        if (!caller || caller != LOCK_CALLER_FLUSH_BATCH) {
            water_lock = s_water_lock && t;
            s_water_lock = 0;
        }
    }
    if (t) target_access(t, access, water_lock);
    if (s_front_from_gpu == slot) {
        s_front_from_gpu = -1;
        read_last_frame(slot);
    }
}

static void front_written(int slot) {
    lx_surface_view_t v;
    for (int i = 0; i < TARGETS; i++)
        if (s_targets[i].device && lx_ddraw_surface_view(s_targets[i].slot, &v) && v.root == slot) tsync_front_changed(&s_targets[i].sync);
}

void lx_d3d_cpu_written(int slot, const int32_t* rect) {
    flush_for_surface(slot, LX_BATCH_FLUSH_CPU);
    target_t* t;
    lx_surface_view_t v;
    d3dt_rect_t r;
    int text;
    s_textures[slot].override_id = 0;
    if (!lx_ddraw_surface_view(slot, &v)) return;
    t = target_of(slot);
    if (!t || !lx_d3d_gpu()) forget_copy(v.bits);
    if (!lx_d3d_gpu()) return;
    r.left = rect ? rect[0] : 0;
    r.top = rect ? rect[1] : 0;
    r.right = rect ? rect[2] : (long)v.width;
    r.bottom = rect ? rect[3] : (long)v.height;
    front_written(slot);
    text = t && s_text_target == t;
    if (text) s_text_target = NULL;
    if (t && s_polys.target == t) {
        flush_polygon_run(t);
    } else if (t) {
        /* The text overlay's strings forgot their own boxes as they were drawn (lx_d3d_text_box). */
        if (!text) forget_written(t, &r);
        tsync_cpu_wrote(&t->sync);
        d3dt_dirty_add(&t->dirty, &r);
        {
            const tsync_shape_t over = { .box = r };
            add_shape(t, &over);
        }
    }
    if (v.caps & DDSCAPS_TEXTURE) {
        if (!rect) s_textures[slot].stale = 1;
        d3dt_rect_union(&s_textures[slot].dirty, &r);
    }
}

void lx_d3d_text_box(const uint8_t* bits, const int32_t* box) {
    flush_draws_for(LX_BATCH_FLUSH_CPU);
    target_t* t = s_text_target;
    lx_surface_view_t v;
    d3dt_rect_t r;
    if (!t || !copy_of(t, &v) || v.bits != bits) return;
    if (box) {
        r.left = box[0], r.top = box[1], r.right = box[2], r.bottom = box[3];
    } else {
        r = whole(t);
    }
    if (t->lazy) claim_fresh(t, &r);
    tsync_marks_forget(copy_marks(t, v.bits), &r);
}

int lx_d3d_unlocked(int slot) {
    flush_for_surface(slot, LX_BATCH_FLUSH_CPU);
    target_t* t = target_of(slot);
    if (!t || !t->inert_lock) return 0;
    t->inert_lock = 0;
    return 1;
}

int lx_d3d_fill(int slot, const int32_t rect[4], uint32_t color) {
    flush_draws_for(LX_BATCH_FLUSH_CPU);
    lx_surface_view_t v;
    target_t* t = target_of(slot);
    if (!t || !copy_of(t, &v)) return 0;
    return lx_target_clear(slot, 1, rect, LX_D3DCLEAR_TARGET, d3dt_rgb565_to_bgra((uint16_t)color), 0.0f) == LX_D3D_OK;
}

static int format_of(const lx_surface_view_t* v);
static uint32_t palette_bgra(const lx_surface_view_t* v, uint32_t out[PALETTE_ENTRIES]);

static void park_destroy(uint64_t id, void* user) {
    const lx_gpu_ops_t* gpu = (const lx_gpu_ops_t*)user;
    if (gpu->texture_alive(id)) gpu->texture_destroy(id);
}

static double park_now(void) { return (double)jpt_rq_now_ns() / 1e9; }

static tpark_t* park_for(const lx_gpu_ops_t* gpu) {
    const unsigned generation = gpu->generation();
    if (!s_park_ready || s_park.generation != generation) {
        uint64_t budget = 0, usage = 0;
        if (!gpu->memory || !gpu->memory(&budget, &usage)) budget = 0;
        if (s_park_ready) tpark_forget(&s_park, generation);
        else tpark_init(&s_park, 0, generation);
        s_park.budget = tpark_budget(budget);
        s_park_ready = 1;
    }
    return &s_park;
}

static tpark_key_t park_key(const lx_surface_view_t* v, int fmt, unsigned levels, uint32_t palette_sum) {
    tpark_key_t k;
    memset(&k, 0, sizeof k);
    k.w = v->width;
    k.h = v->height;
    k.format = fmt;
    k.levels = levels;
    k.palette_sum = palette_sum;
    k.keyed = v->has_src_key != 0;
    k.key_low = k.keyed ? v->src_key[0] : 0;
    k.key_high = k.keyed ? v->src_key[1] : 0;
    k.hash = d3dt_rows_hash(v->bits, (size_t)v->pitch, v->bytes, 0, 0, v->width, v->height, palette_sum, k.keyed, k.key_low,
                            k.key_high);
    return k;
}

static uint32_t palette_sum_of(const lx_surface_view_t* v, int fmt) {
    uint32_t palette[PALETTE_ENTRIES];
    return fmt == D3DT_FMT_PAL8 ? palette_bgra(v, palette) : 0;
}

/* Takes the texture of a freed surface whose GPU copy is its picture; 1 when the id is no longer the caller's. */
static int park(const lx_gpu_ops_t* gpu, const texture_t* e, const lx_surface_view_t* v) {
    tpark_t* p;
    tpark_key_t k;
    size_t texels;
    const int fmt = v && v->bits ? format_of(v) : D3DT_FMT_UNKNOWN;
    if (fmt == D3DT_FMT_UNKNOWN || e->stale || e->dynamic || !d3dt_rect_empty(&e->dirty) || fmt != e->format ||
        e->generation != gpu->generation() || !e->keyed != !v->has_src_key ||
        (e->keyed && (e->key_low != v->src_key[0] || e->key_high != v->src_key[1])) || palette_sum_of(v, fmt) != e->palette_sum ||
        !gpu->texture_alive(e->id))
        return 0;
    p = park_for(gpu);
    k = park_key(v, fmt, e->levels, e->palette_sum);
    texels = e->levels > 1 ? d3dt_mip_chain_texels(v->width, v->height, e->levels) : (size_t)v->width * v->height;
    tpark_expire(p, park_now(), park_destroy, (void*)gpu);
    if (tpark_put(p, &k, e->id, texels * 4u, park_now(), park_destroy, (void*)gpu)) s_stats.parked_textures++;
    return 1;
}

static int adopt(const lx_gpu_ops_t* gpu, texture_t* e, const lx_surface_view_t* v, int fmt, uint32_t palette_sum) {
    tpark_t* p = park_for(gpu);
    tpark_key_t k;
    uint64_t id;
    if (!p->count) return 0;
    tpark_expire(p, park_now(), park_destroy, (void*)gpu);
    k = park_key(v, fmt, e->levels, palette_sum);
    id = tpark_take(p, &k);
    if (!id) return 0;
    if (!gpu->texture_alive(id)) return 0;
    e->id = id;
    e->generation = gpu->generation();
    e->format = fmt;
    e->keyed = v->has_src_key;
    e->key_low = v->src_key[0];
    e->key_high = v->src_key[1];
    e->palette_sum = palette_sum;
    e->stale = 0;
    memset(&e->dirty, 0, sizeof e->dirty);
    s_stats.adopted_textures++;
    return 1;
}

void lx_d3d_surface_freed(int slot) {
    flush_for_surface(slot, LX_BATCH_FLUSH_TEXTURE);
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    lx_surface_view_t v;
    texture_t* e = &s_textures[slot];
    const int viewed = lx_ddraw_surface_view(slot, &v);
    if (gpu && e->id && !park(gpu, e, viewed ? &v : NULL)) gpu->texture_destroy(e->id);
    if (viewed) {
        fx_water_surface_freed((const void*)(uintptr_t)(slot + 1), (uintptr_t)v.bits,
                               v.bits ? (uintptr_t)v.bits + (uintptr_t)v.pitch * v.height : 0);
        forget_copy(v.bits);
    }
    for (unsigned i = 0; i < LX_GPU_WAVE_SLOTS; i++)
        if (s_waves[i].drawn == slot) s_waves[i].drawn = -1;
    memset(e, 0, sizeof *e);
    if (s_front_from_gpu == slot) s_front_from_gpu = -1;
}

/* ---- the device ---- */

int lx_target_attach(lx_device_t* dev) {
    target_t* t = NULL;
    lx_surface_view_t v;
    if (target_of(dev->target) || !lx_ddraw_surface_view(dev->target, &v)) return 0;
    for (int i = 0; i < TARGETS && !t; i++)
        if (!s_targets[i].device) t = &s_targets[i];
    if (!t) return 0;
    memset(t, 0, sizeof *t);
    t->slot = dev->target;
    t->w = v.width;
    t->h = v.height;
    t->reference = (uint16_t*)calloc((size_t)t->w * t->h, sizeof(uint16_t));
    t->scratch = (uint32_t*)calloc((size_t)t->w * t->h, sizeof(uint32_t));
    if (!t->reference || !t->scratch) {
        free_target(t);
        return 0;
    }
    t->device = dev;
    tsync_attach(&t->sync);
    tsync_marks_reset(&t->reference_marks, t->w, t->h);
    if (v.bits && v.bytes == 2)
        for (uint32_t y = 0; y < t->h; y++)
            memcpy(t->reference + (size_t)y * t->w, v.bits + (size_t)y * (size_t)v.pitch, (size_t)t->w * 2u);
    return 1;
}

void lx_target_detach(lx_device_t* dev) {
    flush_draws_for(LX_BATCH_FLUSH_DEVICE);
    target_t* t = target_of(dev->target);
    if (!t || t->device != dev) return;
    if (s_polys.target == t) s_polys.target = NULL;
    if (s_text_target == t) s_text_target = NULL;
    s_polys.pending = 0;
    apply(t, tsync_gpu_release(&t->sync), NULL);
    free_target(t);
}

static void batch_scene(const lx_device_t* dev, const target_t* t);

void lx_target_begin_scene(lx_device_t* dev) {
    target_t* t = target_of(dev->target);
    batch_scene(dev, t);
    if (t) begin(t);
}

/* ---- textures ---- */

static int format_of(const lx_surface_view_t* v) {
    return d3dt_format_from_pixelformat(v->pf[1], v->pf[3], v->pf[4], v->pf[5], v->pf[6], v->pf[7]);
}

static uint32_t palette_bgra(const lx_surface_view_t* v, uint32_t out[PALETTE_ENTRIES]) {
    uint32_t sum = 2166136261u;
    for (uint32_t i = 0; i < PALETTE_ENTRIES; i++) {
        uint32_t e = v->palette ? v->palette[i] : 0;
        out[i] = 0xFF000000u | (e & 0xFFu) << 16 | (e & 0xFF00u) | ((e >> 16) & 0xFFu);
        sum = (sum ^ out[i]) * 16777619u;
    }
    return sum;
}

static int send(const lx_gpu_ops_t* gpu, texture_t* e, const jpt_render_tex_desc_t* desc, const uint32_t* texels,
                const jpt_render_rect_t* rect) {
    s_stats.texture_uploads++;
    if (!e->id || !gpu->texture_alive(e->id)) {
        e->id = gpu->texture_create(desc, texels);
        return e->id != 0;
    }
    if (rect) s_stats.partial_uploads++;
    return gpu->texture_update(e->id, desc, texels, rect);
}

typedef struct {
    const lx_surface_view_t* v;
    uint32_t* rows;
    const uint32_t* palette;
    int fmt;
    uint32_t x0, y0, w;
} convert_job_t;

static void convert_band(void* ctx, unsigned band, unsigned first, unsigned end) {
    const convert_job_t* j = (const convert_job_t*)ctx;
    const lx_surface_view_t* v = j->v;
    (void)band;
    for (uint32_t y = j->y0 + first; y < j->y0 + end; y++) {
        const uint8_t* in = v->bits + (size_t)y * (size_t)v->pitch + (size_t)j->x0 * v->bytes;
        uint32_t* out = j->rows + (size_t)y * v->width + j->x0;
        if (j->fmt == D3DT_FMT_PAL8) d3dt_convert_row_pal8(in, out, j->w, j->palette, v->has_src_key, v->src_key[0], v->src_key[1]);
        else d3dt_convert_row(j->fmt, in, out, j->w, v->has_src_key, v->src_key[0], v->src_key[1]);
    }
}

static int upload(const lx_gpu_ops_t* gpu, texture_t* e, const lx_surface_view_t* v, int fmt, const jpt_render_rect_t* rect,
                  const uint32_t* palette) {
    const size_t texels = (size_t)v->width * v->height;
    const size_t chain = e->levels > 1 ? d3dt_mip_chain_texels(v->width, v->height, e->levels) : texels;
    const uint32_t x0 = rect ? (uint32_t)rect->x : 0, y0 = rect ? (uint32_t)rect->y : 0;
    const uint32_t w = rect ? rect->w : v->width, h = rect ? rect->h : v->height;
    const uint32_t low = v->src_key[0], high = v->src_key[1];
    jpt_render_tex_desc_t desc;
    convert_job_t job;
    uint32_t* rows;
    int64_t start;
    memset(&desc, 0, sizeof desc);
    desc.width = v->width;
    desc.height = v->height;
    desc.pitch = v->width * 4u;
    desc.format = JPT_TEXFMT_BGRA8888_PREPARED;
    desc.has_alpha = d3dt_format_has_alpha(fmt);
    desc.mip_levels = e->levels > 1 ? e->levels : 0;
    desc.has_colorkey = v->has_src_key;
    desc.colorkey_lo = low;
    desc.colorkey_hi = high;
    start = jpt_rq_now_ns();
    rows = (uint32_t*)grow(&s_texel_buf, chain * 4u);
    if (!rows) return 0;
    job.v = v, job.rows = rows, job.palette = palette, job.fmt = fmt, job.x0 = x0, job.y0 = y0, job.w = w;
    if (rw_pool() && rw_split_bands(h, w, rw_threads()) > 1) fm_count(FM_TEXTURE_BANDED_UPLOADS, 1);
    rw_split_rows(h, w, convert_band, &job);
    if (e->levels > 1) {
        int64_t mark = jpt_rq_now_ns();
        fm_time(FM_T_TEX_CONVERT, (double)(mark - start) / 1e6);
        d3dt_build_mips_split(rows, v->width, v->height, e->levels, d3dt_alpha_kind(rows, texels), rw_split_rows);
        fm_time(FM_T_TEX_MIPS, (double)(jpt_rq_now_ns() - mark) / 1e6);
        fm_time(FM_T_TEX_PREP_GUEST, (double)(jpt_rq_now_ns() - start) / 1e6);
    } else if (desc.has_alpha || desc.has_colorkey) {
        d3dt_fill_transparent_graded(rows + (size_t)y0 * v->width + x0, v->width, w, h, 0, rw_split_rows);
    }
    return send(gpu, e, &desc, rows, rect);
}

static unsigned levels_for(const lx_gpu_ops_t* gpu, const texture_t* e, const lx_surface_view_t* v) {
    return !e->dynamic && gpu->uses_mips() ? d3dt_mip_count(v->width, v->height) : 1;
}

#define OVERRIDE_POOL_SIDE 256u
static unsigned s_override_generation;

static void drop_overrides(const lx_gpu_ops_t* gpu) {
    for (int i = 0; i < JPT_TEXHW_FILES_MAX; i++)
        for (int k = 0; k < JPT_TEXHW_CLASSES; k++) {
            if (gpu && s_overrides[i][k] && gpu->texture_alive(s_overrides[i][k])) gpu->texture_destroy(s_overrides[i][k]);
            s_overrides[i][k] = 0;
        }
}

/* A custom level's picture that stands for the texture. */
static uint64_t override_picture(const lx_gpu_ops_t* gpu, int id, jpt_texhw_class_t as, int alpha) {
    jpt_render_tex_desc_t desc;
    jpt_picture_t picture;
    uint64_t* at;
    if (s_override_generation != jpt_texhw_generation()) {
        drop_overrides(gpu);
        s_override_generation = jpt_texhw_generation();
    }
    if (id < 1 || id > JPT_TEXHW_FILES_MAX) return 0;
    at = &s_overrides[id - 1][as];
    if (*at && !gpu->texture_alive(*at)) *at = 0;
    if (*at || jpt_texhw_picture(id, as, &picture) <= 0) return *at;
    memset(&desc, 0, sizeof desc);
    desc.width = picture.width;
    desc.height = picture.height;
    desc.pitch = picture.width * 4u;
    desc.format = JPT_TEXFMT_BGRA8888_PREPARED;
    desc.has_alpha = alpha;
    desc.mip_levels = gpu->uses_mips() && picture.levels > 1 ? (uint32_t)picture.levels : 0;
    desc.standalone = picture.width > OVERRIDE_POOL_SIDE || picture.height > OVERRIDE_POOL_SIDE;
    *at = gpu->texture_create(&desc, picture.bgra);
    jpt_picture_free(&picture);
    return *at;
}

static uint64_t override_for(const lx_gpu_ops_t* gpu, int id, int fmt) {
    const int alpha = d3dt_format_has_alpha(fmt);
    return override_picture(gpu, id, !alpha ? JPT_TEXHW_OPAQUE : fmt == D3DT_FMT_ARGB1555 ? JPT_TEXHW_CUTOUT : JPT_TEXHW_BLENDED, alpha);
}

/* The normal map of the polygon being drawn, when its picture stands for the texture. */
static void light(const lx_gpu_ops_t* gpu, int slot, uint32_t count, jpt_render_state_t* st) {
    const texture_t* e = &s_textures[slot];
    lx_surface_view_t v;
    if (!e->override_id || (st->lit = jpt_lit_draw(count)) == NULL) return;
    if (lx_ddraw_surface_view(slot, &v) && st->texture_id == override_for(gpu, e->override_id, format_of(&v)))
        st->normal_id = override_picture(gpu, st->lit->normal, JPT_TEXHW_NORMAL, 1);
    if (!st->normal_id) st->lit = NULL;
}

void lx_d3d_texture_override(uint32_t iface, int id) {
    flush_draws_for(LX_BATCH_FLUSH_TEXTURE);
    const int slot = lx_ddraw_texture_from(iface);
    if (slot >= 0) s_textures[slot].override_id = id;
}

/* The surface's texture on the GPU, brought up to date; 0 when it cannot be drawn. */
static uint64_t texture_for(const lx_gpu_ops_t* gpu, int slot) {
    texture_t* e = &s_textures[slot];
    uint32_t palette[PALETTE_ENTRIES], sum = 0;
    lx_surface_view_t v;
    jpt_render_rect_t box;
    int fmt, full, partial;
    if (!lx_ddraw_surface_view(slot, &v) || !v.bits) return 0;
    fmt = format_of(&v);
    if (fmt == D3DT_FMT_UNKNOWN) return 0;
    if (e->override_id) {
        const uint64_t picture = override_for(gpu, e->override_id, fmt);
        if (picture) return picture;
    }
    if (fmt == D3DT_FMT_PAL8) sum = palette_bgra(&v, palette);
    fm_count(e->id ? FM_TEXTURE_HITS : FM_TEXTURE_MISSES, 1);
    if (!e->id) {
        e->levels = levels_for(gpu, e, &v);
        if (s_park_ready && adopt(gpu, e, &v, fmt, sum)) return e->id;
    }
    full = e->stale || !e->id || e->format != fmt || e->keyed != v.has_src_key || e->palette_sum != sum ||
           (v.has_src_key && (e->key_low != v.src_key[0] || e->key_high != v.src_key[1]));
    if (!full && d3dt_rect_empty(&e->dirty)) return e->id;
    if (e->levels > 1 && !full && d3dt_note_upload(&e->history, s_stats.gpu_frames)) {
        gpu->texture_destroy(e->id);
        e->id = 0;
        e->dynamic = 1;
        e->levels = 1;
        full = 1;
        s_stats.dynamic_textures++;
        fm_count(FM_UPLOADS_DEMOTED, 1);
    }
    partial = !full && e->levels <= 1;
    if (partial) {
        d3dt_rect_t d = e->dirty;
        if (d.left < 0) d.left = 0;
        if (d.top < 0) d.top = 0;
        if (d.right > (long)v.width) d.right = (long)v.width;
        if (d.bottom > (long)v.height) d.bottom = (long)v.height;
        partial = !d3dt_rect_empty(&d);
        if (partial) box = as_rect(&d);
    }
    fm_count(!e->id ? FM_UPLOADS_NEW : partial ? FM_UPLOADS_PARTIAL : FM_UPLOADS_FULL, 1);
    if (!upload(gpu, e, &v, fmt, partial ? &box : NULL, palette)) {
        e->stale = 1;
        return 0;
    }
    e->format = fmt;
    e->keyed = v.has_src_key;
    e->key_low = v.src_key[0];
    e->key_high = v.src_key[1];
    e->palette_sum = sum;
    e->generation = gpu->generation();
    e->stale = 0;
    memset(&e->dirty, 0, sizeof e->dirty);
    return e->id;
}

void lx_target_texture_loaded(int dst, int src) {
    flush_for_surface(dst, LX_BATCH_FLUSH_TEXTURE);
    flush_for_surface(src, LX_BATCH_FLUSH_TEXTURE);
    lx_surface_view_t v;
    s_textures[dst].override_id = 0;
    if (!lx_ddraw_surface_view(src, &v) || !v.bits) return;
    lx_d3d_cpu_access(src, CPU_ACCESS_BLT_SOURCE);
    lx_d3d_cpu_access(dst, CPU_ACCESS_BLT_DEST);
    fx_water_loaded((const void*)(uintptr_t)(dst + 1), (const void*)(uintptr_t)(src + 1), (uintptr_t)v.bits, v.pitch, (int)v.width,
                    (int)v.height, (int)v.bytes);
}

/* ---- draws ---- */

/* Each water texture keeps its own wave field. */
static unsigned wave_slot_for(int drawn) {
    unsigned at = 0;
    for (unsigned i = 0; i < LX_GPU_WAVE_SLOTS; i++) {
        if (s_waves[i].drawn == drawn) {
            at = i;
            break;
        }
        if (s_waves[i].used < s_waves[at].used) at = i;
    }
    s_waves[at].used = ++s_wave_clock;
    return at;
}

static int water_draw(const lx_gpu_ops_t* gpu, int texture, const int32_t vp[4], uint32_t rt_w, uint32_t rt_h) {
    const fx_water_link_t* link = fx_water_link((const void*)(uintptr_t)(texture + 1));
    const float* waves = NULL;
    float bounds[4];
    unsigned serial, slot;
    float* buf;
    if (!link || link->width <= 0 || link->height <= 0) return 0;
    buf = (float*)grow(&s_wave_buf, (size_t)link->width * (size_t)link->height * 2u * sizeof(float));
    if (!buf) return 0;
    serial = fx_water_serial();
    slot = wave_slot_for(texture);
    if (s_waves[slot].drawn != texture || s_waves[slot].serial != serial) {
        fx_water_fill(link->bits, link->pitch, link->width, link->height, buf, NULL);
        s_waves[slot].drawn = texture;
        s_waves[slot].serial = serial;
        waves = buf;
        s_stats.wave_uploads++;
    }
    fx_water_scene_bounds(vp[0], vp[1], vp[2], vp[3], (int)rt_w, (int)rt_h, bounds);
    gpu->select_waves(slot);
    gpu->water_params(FX_WATER_STRENGTH, FX_WATER_RHW_METRE, bounds, waves, (uint32_t)link->width, (uint32_t)link->height);
    s_stats.water_draws++;
    return 1;
}

static void state_of(const lx_device_t* dev, jpt_render_state_t* st) {
    const uint32_t* r = dev->render;
    const uint32_t* s = dev->stage[0];
    memset(st, 0, sizeof *st);
    st->z_enable = r[LX_RS_ZENABLE];
    st->z_write = r[LX_RS_ZWRITEENABLE];
    st->z_func = r[LX_RS_ZFUNC];
    st->z_bias = r[LX_RS_ZBIAS];
    st->alpha_blend = r[LX_RS_ALPHABLENDENABLE];
    st->src_blend = r[LX_RS_SRCBLEND];
    st->dst_blend = r[LX_RS_DESTBLEND];
    st->alpha_test = r[LX_RS_ALPHATESTENABLE];
    st->alpha_func = r[LX_RS_ALPHAFUNC];
    st->alpha_ref = d3dt_alpha_ref(r[LX_RS_ALPHAREF]);
    st->fog_enable = r[LX_RS_FOGENABLE];
    st->fog_color = r[LX_RS_FOGCOLOR];
    st->specular_enable = r[LX_RS_SPECULARENABLE];
    st->shade_mode = r[LX_RS_SHADEMODE];
    st->cull_mode = r[LX_RS_CULLMODE];
    st->fill_mode = r[LX_RS_FILLMODE];
    st->colorkey_enable = r[LX_RS_COLORKEYENABLE];
    st->tex_map_blend = r[LX_RS_TEXTUREMAPBLEND];
    st->tex_addr_u = s[LX_TSS_ADDRESSU];
    st->tex_addr_v = s[LX_TSS_ADDRESSV];
    st->tex_mag_filter = s[LX_TSS_MAGFILTER];
    st->tex_min_filter = s[LX_TSS_MINFILTER];
    st->tex_mip_filter = s[LX_TSS_MIPFILTER];
    if (s_early_cutout && st->alpha_test && st->z_enable && st->z_write) st->alpha_blend = 0;
}

void lx_d3d_early_cutout(int on) { s_early_cutout = on != 0; }

static uint32_t skipped(uint32_t hr) {
    s_stats.skipped_draws++;
    return hr;
}

/* Left, top, right and bottom of the device's viewport in target pixels. */
/* The viewport is the same for nearly every draw of a frame: the scaled box is kept for the values it came from. */
static void viewport_box(const lx_device_t* dev, const target_t* t, uint32_t rt_w, uint32_t rt_h, int32_t out[4]) {
    static struct {
        uint32_t key[8];
        int32_t box[4];
        int valid;
    } last;
    uint32_t key[8];
    out[0] = out[1] = 0;
    out[2] = (int32_t)rt_w;
    out[3] = (int32_t)rt_h;
    if (dev->current && dev->current->data_set) {
        const uint32_t* d = dev->current->data;
        d3dt_rect_t r;
        key[0] = d[1], key[1] = d[2], key[2] = d[3], key[3] = d[4], key[4] = t->w, key[5] = t->h, key[6] = rt_w, key[7] = rt_h;
        if (last.valid && !memcmp(last.key, key, sizeof key)) {
            memcpy(out, last.box, sizeof last.box);
            return;
        }
        r = d3dt_scale_rect((long)(int32_t)d[1], (long)(int32_t)d[2], (long)d[3], (long)d[4], t->w, t->h, rt_w, rt_h);
        if (d3dt_rect_empty(&r)) return;
        out[0] = (int32_t)r.left, out[1] = (int32_t)r.top, out[2] = (int32_t)r.right, out[3] = (int32_t)r.bottom;
        memcpy(last.key, key, sizeof key);
        memcpy(last.box, out, sizeof last.box);
        last.valid = 1;
    }
}

typedef struct {
    uint64_t id;
    unsigned generation;
} sky_texture_t;

typedef struct {
    const lx_gpu_ops_t* gpu;
    const lx_device_t* dev;
    float scale_x, scale_y;
} sky_target_t;

void lx_d3d_sky_layers(int on) { s_sky_layers = on; }

void lx_d3d_sky_free(void* gpu) {
    sky_texture_t* t = (sky_texture_t*)gpu;
    const lx_gpu_ops_t* ops = lx_d3d_gpu();
    if (ops && t->id && t->generation == ops->generation()) ops->texture_destroy(t->id);
    free(t);
}

static uint64_t sky_texture(const lx_gpu_ops_t* gpu, const sky_draw_t* draw) {
    sky_texture_t* t = (sky_texture_t*)*draw->gpu;
    jpt_render_tex_desc_t desc;
    if (!t && (*draw->gpu = t = (sky_texture_t*)calloc(1, sizeof *t)) == NULL) return 0;
    if (t->id && t->generation == gpu->generation() && gpu->texture_alive(t->id)) return t->id;
    memset(&desc, 0, sizeof desc);
    desc.width = draw->picture->width;
    desc.height = draw->picture->height;
    desc.pitch = desc.width * 4u;
    desc.format = JPT_TEXFMT_BGRA8888_PREPARED;
    desc.has_alpha = 1;
    desc.mip_levels = gpu->uses_mips() && draw->picture->levels > 1 ? (uint32_t)draw->picture->levels : 0;
    t->id = gpu->texture_create(&desc, draw->picture->bgra);
    t->generation = gpu->generation();
    return t->id;
}

static void sky_layer(void* user, const sky_draw_t* draw) {
    const sky_target_t* s = (const sky_target_t*)user;
    const int blended = draw->pass->blend != JPT_SKY_OPAQUE;
    jpt_render_state_t st;
    jpt_render_vertex_t* out = (jpt_render_vertex_t*)grow(&s_vertex_buf, (size_t)draw->count * sizeof *out);
    if (!out) return;
    memset(&st, 0, sizeof st);
    st.alpha_blend = st.alpha_test = (uint32_t)blended;
    st.src_blend = blended ? BLEND_SRCALPHA : BLEND_ONE;
    st.dst_blend = !blended ? BLEND_ZERO : draw->pass->blend == JPT_SKY_BURN ? BLEND_ONE : BLEND_INVSRCALPHA;
    st.alpha_func = COMPARE_GREATER;
    st.fog_enable = (uint32_t)draw->pass->fog;
    st.fog_color = s->dev->render[LX_RS_FOGCOLOR];
    st.shade_mode = SHADE_GOURAUD;
    st.cull_mode = CULL_NONE;
    st.fill_mode = FILL_SOLID;
    st.tex_map_blend = draw->pass->twice ? D3DT_TBLEND_MODULATEALPHA_2X : MODULATE_ALPHA;
    st.tex_addr_u = draw->pass->wrap_u ? ADDRESS_WRAP : ADDRESS_CLAMP;
    st.tex_addr_v = draw->pass->wrap_v ? ADDRESS_WRAP : ADDRESS_CLAMP;
    st.tex_mag_filter = s->dev->stage[0][LX_TSS_MAGFILTER];
    st.tex_min_filter = s->dev->stage[0][LX_TSS_MINFILTER];
    st.tex_mip_filter = s->dev->stage[0][LX_TSS_MIPFILTER];
    if (draw->picture) {
        if ((st.texture_id = sky_texture(s->gpu, draw)) == 0) return;
        st.has_texture = 1;
    }
    for (int i = 0; i < draw->count; i++) {
        const jpt_sky_screen_vertex_t* v = &draw->vertices[i];
        const jpt_render_vertex_t to = { v->x * s->scale_x, v->y * s->scale_y, v->z, v->rhw, v->diffuse, v->specular, v->u, v->v };
        out[i] = to;
    }
    s->gpu->draw(&st, D3DT_PT_TRIANGLELIST, out, (uint32_t)draw->count, NULL, 0);
}

static void draw_sky_layers(const lx_device_t* dev, target_t* t, const lx_gpu_ops_t* gpu, uint32_t rt_w, uint32_t rt_h, const void* vertices, uint32_t count) {
    const sky_target_t to = { gpu, dev, (float)rt_w / (float)t->w, (float)rt_h / (float)t->h };
    sky_target_t user = to;
    float rect[4];
    if (!sky_layers_rect(vertices, count, rect)) return;
    gpu_write(t);
    s_stats.sky_draws++;
    sky_layers_emit(rect, sky_layer, &user);
}

/* The guest's vertices at the target's scale; D3DTLVERTEX, the game's only layout, is already a jpt_render_vertex_t. */
static void convert_vertices(jpt_render_vertex_t* out, const uint8_t* in, uint32_t count, unsigned stride, unsigned at_diffuse,
                             unsigned at_specular, unsigned at_uv, float scale_x, float scale_y) {
    if (stride == sizeof *out && at_diffuse == 16 && at_specular == 20 && at_uv == 24) {
        memcpy(out, in, (size_t)count * sizeof *out);
        for (uint32_t i = 0; i < count; i++) {
            out[i].sx *= scale_x;
            out[i].sy *= scale_y;
        }
        return;
    }
    for (uint32_t i = 0; i < count; i++, in += stride) {
        float f[4];
        memcpy(f, in, sizeof f);
        out[i].sx = f[0] * scale_x;
        out[i].sy = f[1] * scale_y;
        out[i].sz = f[2];
        out[i].rhw = f[3];
        out[i].diffuse = 0xFFFFFFFFu;
        out[i].specular = 0xFF000000u;
        out[i].tu = out[i].tv = 0.0f;
        if (at_diffuse) memcpy(&out[i].diffuse, in + at_diffuse, 4);
        if (at_specular) memcpy(&out[i].specular, in + at_specular, 4);
        if (at_uv) {
            memcpy(&out[i].tu, in + at_uv, 4);
            memcpy(&out[i].tv, in + at_uv + 4, 4);
        }
    }
}

static lx_draw_chain_t s_chain;

void lx_target_draw_chain(lx_draw_chain_t* out) { *out = s_chain; }

static uint32_t chain_done(int64_t t0, int64_t t1, int64_t t2) {
    const int64_t t3 = perf_section_begin();
    s_chain.sampled++;
    s_chain.validate_ms += perf_section_ms(t0, t1);
    s_chain.prepare_ms += perf_section_ms(t1, t2);
    s_chain.submit_ms += perf_section_ms(t2, t3);
    return LX_D3D_OK;
}

/* ---- batched draws ----
 * A DrawPrimitive that passes the plain checks is recorded with a copy of its vertices and replayed with the others at the next
 * import that is not a state or draw call (guest_thunks.c runs the flush), so the renderer's draw path runs back to back instead of
 * once between stretches of guest code. Consecutive draws with the same state and texture join one indexed triangle list. */

/* Buffers start at the first size and double on demand up to the second; they are kept for the session. */
#define BATCH_GROUPS 512u
#define BATCH_GROUPS_MAX 4096u
#define BATCH_VERTEX_BYTES (1u << 20)
#define BATCH_VERTEX_BYTES_MAX (8u << 20)
#define BATCH_INDICES (1u << 18)
#define BATCH_INDICES_MAX (1u << 21)
#define BATCH_GROUP_VERTICES 60000u
#define BATCH_DRAW_VERTICES 256u
/* Smaller flushes stay on the guest's thread: parts of 32 cost more than they save (linux_d3d_tests, real renderers). */
#define REPLAY_CHUNK_GROUPS 64u
static unsigned s_replay_chunk = REPLAY_CHUNK_GROUPS;
#define BATCH_IMPORT_SLOTS 1024u
#define SHADED_FVF 0x1C4u /* XYZRHW | DIFFUSE | SPECULAR | TEX1 */
/* EndScene replays a scene this large while its vertices are still in cache (log 604); smaller ones join the next scene. */
#define BATCH_SCENE_JOIN_BYTES (256u << 10)

typedef struct {
    jpt_render_state_t st;
    int32_t vp[4];
    uint32_t fvf, stride, vertex_off, vertices, index_off, indices, draws, first_type, first_count;
    float scale_x, scale_y;
    int slot;
} group_t;

static struct {
    int enabled, pending, handed_off;
    lx_device_t* dev;
    target_t* t;
    const lx_gpu_ops_t* gpu;
    unsigned epoch, generation, ngroups, serial;
    size_t bytes_used, index_used, cap_groups, cap_bytes, cap_indices;
    uint8_t* bytes;
    uint16_t* indices;
    group_t* groups;
} B;

unsigned lx_draw_epoch;

static lx_batch_stats_t s_bs;

static int batch_alloc(void) {
    B.bytes = (uint8_t*)malloc(BATCH_VERTEX_BYTES);
    B.indices = (uint16_t*)malloc(BATCH_INDICES * sizeof *B.indices);
    B.groups = (group_t*)malloc(BATCH_GROUPS * sizeof *B.groups);
    if (B.bytes && B.indices && B.groups) {
        B.cap_bytes = BATCH_VERTEX_BYTES, B.cap_indices = BATCH_INDICES, B.cap_groups = BATCH_GROUPS;
        s_bs.buffer_bytes += BATCH_VERTEX_BYTES + BATCH_INDICES * sizeof *B.indices + BATCH_GROUPS * sizeof *B.groups;
        return 1;
    }
    free(B.bytes);
    free(B.indices);
    free(B.groups);
    B.bytes = NULL, B.indices = NULL, B.groups = NULL;
    return 0;
}

/* Doubles *cap until it holds need items (of unit bytes), up to max; the contents and the offsets into them are kept. */
static int batch_grow(void** buffer, size_t* cap, size_t need, size_t max, size_t unit) {
    size_t n = *cap;
    void* grown;
    while (n < need) n *= 2;
    if (n > max) return 0;
    if (!(grown = realloc(*buffer, n * unit))) return 0;
    s_bs.buffer_bytes += (n - *cap) * unit;
    s_bs.buffer_growths++;
    *buffer = grown;
    *cap = n;
    return 1;
}

/* Room for one more draw of `bytes` vertex bytes, in a new group when new_group; 0 when the buffers cannot grow. */
static int batch_room(size_t bytes, int new_group) {
    if (new_group && B.ngroups + 1u > B.cap_groups &&
        !batch_grow((void**)&B.groups, &B.cap_groups, B.ngroups + 1u, BATCH_GROUPS_MAX, sizeof *B.groups))
        return 0;
    if (B.bytes_used + bytes + 16u > B.cap_bytes &&
        !batch_grow((void**)&B.bytes, &B.cap_bytes, B.bytes_used + bytes + 16u, BATCH_VERTEX_BYTES_MAX, 1))
        return 0;
    return B.index_used + 6u * BATCH_DRAW_VERTICES <= B.cap_indices ||
           batch_grow((void**)&B.indices, &B.cap_indices, B.index_used + 6u * BATCH_DRAW_VERTICES, BATCH_INDICES_MAX, sizeof *B.indices);
}

/* d3dt_fan/strip/list_indices written straight as the 16-bit list the group replays. */
static unsigned tri_indices16(uint32_t type, uint32_t base, uint32_t count, uint16_t* out) {
    unsigned n = 0;
    if (type == D3DT_PT_TRIANGLEFAN) {
        for (uint32_t i = 1; i + 1 < count; i++) {
            out[n++] = (uint16_t)(base + i);
            out[n++] = (uint16_t)(base + i + 1);
            out[n++] = (uint16_t)base;
        }
    } else if (type == D3DT_PT_TRIANGLESTRIP) {
        for (uint32_t i = 0; i + 2 < count; i++) {
            out[n++] = (uint16_t)(base + i);
            out[n++] = (uint16_t)(base + i + ((i & 1) ? 2 : 1));
            out[n++] = (uint16_t)(base + i + ((i & 1) ? 1 : 2));
        }
    } else {
        n = count - count % 3;
        for (uint32_t i = 0; i < n; i++) out[i] = (uint16_t)(base + i);
    }
    return n;
}

static void push_indices(group_t* g, uint32_t type, uint32_t base, uint32_t count) {
    const unsigned n = tri_indices16(type, base, count, B.indices + B.index_used);
    B.index_used += n;
    g->indices += n;
}

static void group_append(group_t* g, uint32_t type, const uint8_t* in, uint32_t count) {
    if (g->draws == 1) push_indices(g, g->first_type, 0, g->first_count);
    memcpy(B.bytes + g->vertex_off + (size_t)g->vertices * g->stride, in, (size_t)count * g->stride);
    if (g->draws) push_indices(g, type, g->vertices, count);
    else g->first_type = type, g->first_count = count;
    g->vertices += count;
    g->draws++;
    B.bytes_used = g->vertex_off + (size_t)g->vertices * g->stride;
}

static int takes_records(const lx_gpu_ops_t* gpu) { return gpu && (gpu->draw_guest || gpu->draw_tl); }

static int shade_capable(const lx_gpu_ops_t* gpu) {
    return gpu && gpu->shade_ready && gpu->shade_materials && gpu->shade_fog && gpu->shade_ready();
}

/* Writes the colours the original code computes into the guest's shaded vertices; returns 0, the draw's new state. */
static int unshade(uint32_t vertices_va, uint32_t count) {
    void* v = gm_ptr_checked(vertices_va, count * VERTEX_SHADE_STRIDE, 1);
    if (v) vertex_shade_expand(v, count);
    return 0;
}

static unsigned long long s_import_flushes[BATCH_IMPORT_SLOTS];

static void draw_group(const lx_gpu_ops_t* gpu, const group_t* g, const uint8_t* bytes, const uint16_t* indices) {
    const void* v = bytes + g->vertex_off;
    const int single = g->draws == 1;
    const int prim = single ? (int)g->first_type : D3DT_PT_TRIANGLELIST;
    const uint16_t* ix = single ? NULL : indices + g->index_off;
    const uint32_t nix = single ? 0 : g->indices;
    gpu->scissor(1, g->vp[0], g->vp[1], (uint32_t)(g->vp[2] - g->vp[0]), (uint32_t)(g->vp[3] - g->vp[1]));
    if (gpu->draw_guest) gpu->draw_guest(&g->st, prim, g->fvf, v, g->vertices, ix, nix);
    else gpu->draw_tl(&g->st, prim, (const jpt_render_vertex_t*)v, g->vertices, ix, nix, g->scale_x, g->scale_y);
}

static void count_group(target_t* t, const group_t* g, int drawn) {
    if (drawn) {
        if (g->st.z_write) t->ao_scene = 1;
        s_stats.draws += g->draws;
        s_stats.guest_vertex_draws += g->draws;
        s_bs.replayed += g->draws;
    } else {
        s_stats.skipped_draws += g->draws;
    }
    s_stats.batched_draws += g->draws;
    s_stats.batch_groups++;
    s_bs.groups++;
    if (g->draws > s_bs.largest_group) s_bs.largest_group = g->draws;
}

/* The groups the replay thread draws; their buffers trade places with the batch's at each hand-off. */
static struct {
    const lx_gpu_ops_t* gpu;
    const uint32_t (*materials)[4];
    uint32_t material_count, fog_count;
    unsigned ngroups;
    size_t cap_groups, cap_bytes, cap_indices;
    uint8_t* bytes;
    uint16_t* indices;
    group_t* groups;
} C;

static void swap_chunk_buffers(void) {
#define TRADE(field)             \
    do {                         \
        __typeof__(B.field) held = B.field; \
        B.field = C.field;       \
        C.field = held;          \
    } while (0)
    TRADE(cap_groups);
    TRADE(cap_bytes);
    TRADE(cap_indices);
    TRADE(bytes);
    TRADE(indices);
    TRADE(groups);
#undef TRADE
}

static void replay_chunk(void* unused) {
    (void)unused;
    if (C.fog_count) C.gpu->shade_fog(&vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, C.fog_count);
    if (C.material_count) C.gpu->shade_materials(C.materials, C.material_count);
    for (unsigned i = 0; i < C.ngroups; i++) draw_group(C.gpu, &C.groups[i], C.bytes, C.indices);
}

/* The groups recorded so far go to the replay thread while the guest records on; it never waits for that thread. The batch
 * stays pending, so whatever depends on those draws still passes through flush_draws_for, which waits. */
static void hand_off(void) {
    const lx_gpu_ops_t* real = lx_replay_real(B.gpu);
    if (!real) return;
    if (!lx_replay_idle()) {
        s_bs.handoff_busy++;
        return;
    }
    if (B.gpu->generation() != B.generation) {
        s_bs.handoff_stale++;
        return;
    }
    if (!C.bytes) {
        swap_chunk_buffers();
        const int allocated = batch_alloc();
        swap_chunk_buffers();
        if (!allocated) return;
    }
    /* As in flush_draws_for: nothing the surface sync touches may replay the batch from inside it. */
    B.pending = 0;
    gpu_write(B.t);
    B.pending = 1;
    const int shades = shade_capable(B.gpu);
    for (unsigned i = 0; i < B.ngroups; i++) {
        group_t* g = &B.groups[i];
        if (g->st.shaded && !shades) {
            vertex_shade_expand(B.bytes + g->vertex_off, g->vertices);
            g->st.shaded = 0;
        }
    }
    C.gpu = real;
    C.material_count = C.fog_count = 0;
    if (shades) {
        C.materials = vertex_shade_table(&C.material_count);
        C.fog_count = vertex_shade_fog.count;
    }
    C.ngroups = B.ngroups;
    s_bs.handoffs++;
    s_bs.worker_groups += B.ngroups;
    B.handed_off = 1;
    swap_chunk_buffers();
    B.ngroups = 0;
    B.bytes_used = B.index_used = 0;
    lx_replay_submit(replay_chunk, NULL);
    /* Released after the submit: a release that destroys a texture waits for the draws that use it. */
    target_t* t = B.t;
    for (unsigned i = 0; i < C.ngroups; i++) {
        const group_t* g = &C.groups[i];
        count_group(t, g, 1);
        if (g->slot >= 0) lx_ddraw_surface_release(g->slot);
    }
}

static void flush_draws_for(lx_batch_flush_t why) {
    target_t* t = B.t;
    const lx_gpu_ops_t* gpu;
    int fresh;
    int64_t started;
    if (!B.pending) return;
    B.pending = 0;
    started = perf_section_begin();
    lx_replay_wait();
    if (!B.handed_off) s_bs.flushes_serial++;
    B.handed_off = 0;
    gpu = begin(t);
    fresh = gpu && gpu->generation() == B.generation;
    if (gpu) gpu_write(t);
    const int shades = shade_capable(gpu);
    if (shades) {
        uint32_t n;
        const uint32_t (*materials)[4] = vertex_shade_table(&n);
        if (vertex_shade_fog.count)
            gpu->shade_fog(&vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
        if (n) gpu->shade_materials(materials, n);
    }
    s_stats.batch_flushes++;
    s_bs.flushes[why]++;
    for (unsigned i = 0; i < B.ngroups; i++) {
        group_t* g = &B.groups[i];
        int draw = gpu != NULL;
        if (draw && !fresh && g->slot >= 0) {
            g->st.texture_id = texture_for(gpu, g->slot);
            draw = g->st.texture_id != 0;
        }
        if (g->st.shaded && !shades) {
            vertex_shade_expand(B.bytes + g->vertex_off, g->vertices);
            g->st.shaded = 0;
        }
        if (draw) draw_group(gpu, g, B.bytes, B.indices);
        count_group(t, g, draw);
        if (g->slot >= 0) lx_ddraw_surface_release(g->slot);
    }
    B.ngroups = 0;
    B.bytes_used = B.index_used = 0;
    perf_section_commit(PS_DRAW_REPLAY, started, perf_section_begin());
}

/* A texture none of the recorded draws uses: its texels reach the GPU only through texture_for, which replays the batch
 * first (texture_moves), so the CPU may read or write it while the draws stay recorded. */
static int unbatched_texture(int slot) {
    lx_surface_view_t v;
    if (slot < 0 || slot == s_front_from_gpu || s_textures[slot].batched == B.serial || target_of(slot)) return 0;
    if (!lx_ddraw_surface_view(slot, &v) || !(v.caps & DDSCAPS_TEXTURE)) return 0;
    for (int i = 0; i < TARGETS; i++) {
        lx_surface_view_t tv;
        if (s_targets[i].device && lx_ddraw_surface_view(s_targets[i].slot, &tv) && tv.root == slot) return 0;
    }
    return 1;
}

static void flush_for_surface(int slot, lx_batch_flush_t why) {
    if (B.pending && !unbatched_texture(slot)) flush_draws_for(why);
}

void lx_target_flush_draws(void) { flush_draws_for(LX_BATCH_FLUSH_TEST); }
void lx_target_flush_draws_for(lx_batch_flush_t why) { flush_draws_for(why); }

static void import_flush(uint32_t va) {
    const uint32_t at = (va - GM_THUNK_LO) / HT_STRIDE;
    if (va && at < BATCH_IMPORT_SLOTS) s_import_flushes[at]++;
    flush_draws_for(va ? LX_BATCH_FLUSH_IMPORT : LX_BATCH_FLUSH_RELEASE);
}

/* Draws recorded in the scenes before stay recorded across EndScene and BeginScene on the same device and target: every
 * dependency between scenes (Lock, Blt, Flip, a new target, a texture upload, a state read) is an import that replays them. */
static void batch_scene(const lx_device_t* dev, const target_t* t) {
    if (!B.pending) return;
    if (dev != B.dev || t != B.t) flush_draws_for(LX_BATCH_FLUSH_SCENE);
    else s_bs.scenes_joined++;
}

void lx_target_end_scene(const lx_device_t* dev) {
    if (B.pending && B.dev == dev && B.bytes_used > BATCH_SCENE_JOIN_BYTES) flush_draws_for(LX_BATCH_FLUSH_SCENE);
}

static void batch_drop(void) {
    lx_replay_wait();
    B.pending = 0;
    B.ngroups = 0;
    B.handed_off = 0;
    B.bytes_used = B.index_used = 0;
}

void lx_d3d_set_replay_chunk(unsigned groups) { s_replay_chunk = groups ? groups : REPLAY_CHUNK_GROUPS; }

void lx_d3d_batch_stats(lx_batch_stats_t* out) {
    *out = s_bs;
    out->active = B.enabled && takes_records(lx_d3d_gpu());
    out->top_imports = 0;
    for (unsigned i = 0; i < BATCH_IMPORT_SLOTS; i++) {
        const unsigned long long c = s_import_flushes[i];
        unsigned n = out->top_imports, at = n;
        if (!c) continue;
        while (at > 0 && out->top_import_flushes[at - 1] < c) at--;
        if (at >= LX_BATCH_TOP_IMPORTS) continue;
        if (n < LX_BATCH_TOP_IMPORTS) n++;
        for (unsigned k = n - 1; k > at; k--) {
            out->top_import_flushes[k] = out->top_import_flushes[k - 1];
            out->top_import_va[k] = out->top_import_va[k - 1];
        }
        out->top_import_flushes[at] = c;
        out->top_import_va[at] = GM_THUNK_LO + HT_STRIDE * i;
        out->top_imports = n;
    }
}

const char* lx_d3d_draw_batching_state(void) {
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    if (!B.enabled) return "off (JPT_DRAW_BATCH=0)";
    if (!takes_records(gpu)) return "on, waiting for a renderer that takes the guest's vertices (none yet: draws go straight through)";
    return gpu->draw_guest ? "on: draws are recorded and replayed together into the renderer's guest-vertex path"
                           : "on: draws with the D3DTLVERTEX layout are recorded and replayed together";
}

void lx_target_set_batching(int on) {
    /* Recorded draws hold copies of their vertices and references to their textures: memory, clock and input reads cannot change them.
     * Lock, Unlock and Load replay them from flush_for_surface when the surface is one the draws depend on. */
    static const char* const quiet_calls[] = { "free", "malloc", "calloc", "realloc", "??2@YAPAXI@Z", "??3@YAXPAX@Z", "VirtualAlloc",
                                               "VirtualFree", "HeapAlloc", "HeapFree", "HeapReAlloc", "HeapSize", "GetTickCount",
                                               "timeGetTime", "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetAsyncKeyState",
                                               "GetKeyState", "__RTDynamicCast", "_msize", "?set_new_handler@@YAP6AXXZP6AXXZ@Z",
                                               "IDirectDrawSurface::GetSurfaceDesc", "IDirectDrawSurface::Lock", "IDirectDrawSurface::Unlock",
                                               "IDirect3DTexture2::Load" };
    flush_draws_for(LX_BATCH_FLUSH_RENDERER);
    B.enabled = on != 0;
    s_bs.requested = B.enabled;
    ht_batch_hook(B.enabled ? &B.pending : NULL, import_flush);
    ht_batch_safe_named(B.enabled ? quiet_calls : NULL, sizeof quiet_calls / sizeof quiet_calls[0]);
}

/* The draw would upload the texture or create it again: draws recorded before it replay first, with the texels they saw. */
static int texture_moves(const lx_gpu_ops_t* gpu, int slot) {
    const texture_t* e = &s_textures[slot];
    return !e->id || e->stale || !d3dt_rect_empty(&e->dirty) || e->generation != gpu->generation();
}

#define REFUSE(reason) (*why = (reason), -1)

/* The record of one draw: -1 when it is not one the batch takes (the caller flushes and draws it directly), else its result.
 * *why is set when the draw was not recorded, a texture that cannot be drawn included (its result is then the direct path's). */
static int64_t batch_open(lx_device_t* dev, uint32_t type, uint32_t fvf, unsigned stride, int tl_layout, const uint8_t* in, uint32_t count,
                          int shaded, lx_batch_refusal_t* why) {
    target_t* t = target_of(dev->target);
    group_t* g;
    const lx_gpu_ops_t* gpu;
    jpt_render_state_t st;
    uint32_t rt_w = 0, rt_h = 0;
    int32_t vp[4];
    int slot;
    if (!t) return REFUSE(LX_BATCH_REFUSE_TARGET);
    if (B.pending && t != B.t) flush_draws_for(LX_BATCH_FLUSH_SCENE);
    gpu = B.pending ? B.gpu : begin(t);
    if (!gpu || (!gpu->draw_guest && !(gpu->draw_tl && tl_layout))) return REFUSE(LX_BATCH_REFUSE_RENDERER);
    gpu->target_size(&rt_w, &rt_h);
    if (!rt_w || !rt_h) return REFUSE(LX_BATCH_REFUSE_TARGET);
    viewport_box(dev, t, rt_w, rt_h, vp);
    state_of(dev, &st);
    st.shaded = (uint32_t)shaded;
    slot = dev->texture[0];
    if (slot >= 0) {
        uint64_t id;
        if (s_textures[slot].override_id) return REFUSE(LX_BATCH_REFUSE_OVERRIDE);
        if (s_water_on && st.alpha_blend && st.src_blend == BLEND_SRCALPHA && st.dst_blend == BLEND_INVSRCALPHA &&
            fx_water_link((const void*)(uintptr_t)(slot + 1)))
            return REFUSE(LX_BATCH_REFUSE_WATER);
        if (B.pending && texture_moves(gpu, slot)) flush_draws_for(LX_BATCH_FLUSH_UPLOAD);
        id = texture_for(gpu, slot);
        if (!id) {
            *why = LX_BATCH_REFUSE_TEXTURE;
            return skipped(LX_D3D_OK);
        }
        st.texture_id = id;
        st.has_texture = 1;
    }
    g = B.ngroups ? &B.groups[B.ngroups - 1] : NULL;
    if (g && B.pending && dev == B.dev && fvf == g->fvf && slot == g->slot && g->vertices + count <= BATCH_GROUP_VERTICES &&
        !memcmp(&g->st, &st, sizeof st) && !memcmp(g->vp, vp, sizeof vp)) {
        B.epoch = lx_draw_epoch;
        group_append(g, type, in, count);
        return LX_D3D_OK;
    }
    if (B.pending && B.ngroups >= s_replay_chunk) {
        hand_off();
        if (!B.ngroups && !batch_room((size_t)count * stride, 1)) return REFUSE(LX_BATCH_REFUSE_MEMORY);
    }
    if (!B.pending) {
        B.dev = dev;
        B.t = t;
        B.gpu = gpu;
        B.generation = gpu->generation();
        B.pending = 1;
        B.serial++;
    }
    g = &B.groups[B.ngroups++];
    memset(g, 0, sizeof *g);
    g->st = st;
    memcpy(g->vp, vp, sizeof vp);
    g->fvf = fvf;
    g->stride = stride;
    g->scale_x = (float)rt_w / (float)t->w;
    g->scale_y = (float)rt_h / (float)t->h;
    g->slot = slot;
    if (slot >= 0) s_textures[slot].batched = B.serial;
    g->vertex_off = (uint32_t)((B.bytes_used + 15u) & ~(size_t)15u);
    g->index_off = (uint32_t)B.index_used;
    if (slot >= 0) lx_ddraw_surface_addref(slot);
    if (st.z_enable) note_scene_view(vp, rt_w, rt_h);
    B.epoch = lx_draw_epoch;
    group_append(g, type, in, count);
    return LX_D3D_OK;
}

static int64_t batch_record(lx_device_t* dev, uint32_t type, uint32_t fvf, uint32_t vertices_va, uint32_t count, int shaded,
                            lx_batch_refusal_t* why) {
    group_t* g = B.ngroups ? &B.groups[B.ngroups - 1] : NULL;
    unsigned stride = 0, at_diffuse = 0, at_specular = 0, at_uv = 0;
    const uint8_t* in;
    if (type < D3DT_PT_TRIANGLELIST || type > D3DT_PT_TRIANGLEFAN) return REFUSE(LX_BATCH_REFUSE_PRIMITIVE);
    if (count < 3 || count > BATCH_DRAW_VERTICES) return REFUSE(LX_BATCH_REFUSE_SIZE);
    if (s_sky_layers || s_sky_drawing) return REFUSE(LX_BATCH_REFUSE_SKY);
    if (!dev->in_scene) return REFUSE(LX_BATCH_REFUSE_SCENE);
    if (!d3dt_fvf_layout(fvf, &stride, &at_diffuse, &at_specular, &at_uv)) return REFUSE(LX_BATCH_REFUSE_FORMAT);
    in = (const uint8_t*)gm_ptr_checked(vertices_va, count * stride, 0);
    if (!in || !d3dt_primitive_count((int)type, count)) return REFUSE(LX_BATCH_REFUSE_MEMORY);
    if (!B.bytes && !batch_alloc()) return REFUSE(LX_BATCH_REFUSE_MEMORY);
    if (B.pending && (dev != B.dev || !batch_room((size_t)count * stride, 1))) {
        flush_draws_for(dev != B.dev ? LX_BATCH_FLUSH_DEVICE : LX_BATCH_FLUSH_FULL);
        g = NULL;
    }
    if (g) g = &B.groups[B.ngroups - 1];
    if (g && B.pending && lx_draw_epoch == B.epoch && fvf == g->fvf && g->st.shaded == (uint32_t)shaded &&
        g->vertices + count <= BATCH_GROUP_VERTICES) {
        group_append(g, type, in, count);
        return LX_D3D_OK;
    }
    return batch_open(dev, type, fvf, stride, stride == sizeof(jpt_render_vertex_t) && at_diffuse == 16 && at_specular == 20 && at_uv == 24, in,
                      count, shaded, why);
}

#undef REFUSE

static uint32_t draw_now(lx_device_t* dev, uint32_t type, uint32_t fvf, uint32_t vertices_va, uint32_t count, const uint16_t* indices,
                         uint32_t index_count) {
    target_t* t = target_of(dev->target);
    int64_t t0 = 0, t1 = 0, t2 = 0;
    unsigned stride = 0, at_diffuse = 0, at_specular = 0, at_uv = 0;
    const lx_gpu_ops_t* gpu;
    const uint8_t* in;
    jpt_render_vertex_t* out;
    jpt_render_state_t st;
    uint32_t rt_w = 0, rt_h = 0;
    int32_t vp[4];
    float scale_x, scale_y;
    if ((++s_chain.draws & (LX_DRAW_CHAIN_SAMPLE - 1u)) == 0 && fm_deep()) t0 = perf_section_begin();
    if (!t || type < D3DT_PT_POINTLIST || type > D3DT_PT_TRIANGLEFAN) return skipped(LX_DDERR_INVALIDPARAMS);
    if (!d3dt_fvf_layout(fvf, &stride, &at_diffuse, &at_specular, &at_uv)) return skipped(LX_DDERR_INVALIDPARAMS);
    if (!dev->in_scene) return skipped(LX_D3DERR_SCENE_NOT_IN_SCENE);
    if (!count || !d3dt_primitive_count((int)type, indices ? index_count : count)) return LX_D3D_OK;
    if (count > 0x100000u) return skipped(LX_DDERR_INVALIDPARAMS);
    in = (const uint8_t*)gm_ptr_checked(vertices_va, count * stride, 0);
    if (!in) return skipped(LX_DDERR_INVALIDPARAMS);
    for (uint32_t i = 0; indices && i < index_count; i++)
        if (indices[i] >= count) return skipped(LX_DDERR_INVALIDPARAMS);
    if (t0) t1 = perf_section_begin();
    gpu = begin(t);
    if (!gpu) return skipped(LX_DDERR_GENERIC);
    gpu->target_size(&rt_w, &rt_h);
    if (!rt_w || !rt_h) return skipped(LX_DDERR_GENERIC);
    scale_x = (float)rt_w / (float)t->w;
    scale_y = (float)rt_h / (float)t->h;
    viewport_box(dev, t, rt_w, rt_h, vp);
    gpu->scissor(1, vp[0], vp[1], (uint32_t)(vp[2] - vp[0]), (uint32_t)(vp[3] - vp[1]));
    if (s_sky_layers) {
        s_sky_layers = 0;
        draw_sky_layers(dev, t, gpu, rt_w, rt_h, in, count);
        return LX_D3D_OK;
    }
    state_of(dev, &st);
    if (st.z_enable) note_scene_view(vp, rt_w, rt_h);
    if (dev->texture[0] >= 0) {
        st.texture_id = texture_for(gpu, dev->texture[0]);
        if (!st.texture_id) return skipped(LX_D3D_OK);
        st.has_texture = 1;
        if (!indices) light(gpu, dev->texture[0], count, &st);
    }
    if (s_sky_drawing && s_sky_on && s_sky_usable) {
        gpu->sky_params(s_sky);
        st.sky_mode = 1;
        s_stats.sky_draws++;
    } else if (s_water_on && dev->texture[0] >= 0 && st.alpha_blend && st.src_blend == BLEND_SRCALPHA && st.dst_blend == BLEND_INVSRCALPHA) {
        st.water_mode = (uint32_t)water_draw(gpu, dev->texture[0], vp, rt_w, rt_h);
    }
    if (t0) t2 = perf_section_begin();
    if (gpu->draw_guest) {
        gpu_write(t);
        s_stats.draws++;
        s_stats.guest_vertex_draws++;
        gpu->draw_guest(&st, (int)type, fvf, in, count, indices, index_count);
        if (st.z_write) t->ao_scene = 1;
        return t0 ? chain_done(t0, t1, t2) : LX_D3D_OK;
    }
    if (gpu->draw_tl && stride == sizeof *out && at_diffuse == 16 && at_specular == 20 && at_uv == 24 &&
        ((uintptr_t)in & (_Alignof(jpt_render_vertex_t) - 1)) == 0) {
        gpu_write(t);
        s_stats.draws++;
        s_stats.guest_vertex_draws++;
        gpu->draw_tl(&st, (int)type, (const jpt_render_vertex_t*)(const void*)in, count, indices, index_count, scale_x, scale_y);
        if (st.z_write) t->ao_scene = 1;
        return t0 ? chain_done(t0, t1, t2) : LX_D3D_OK;
    }
    out = (jpt_render_vertex_t*)grow(&s_vertex_buf, (size_t)count * sizeof *out);
    if (!out) return skipped(LX_DDERR_OUTOFMEMORY);
    convert_vertices(out, in, count, stride, at_diffuse, at_specular, at_uv, scale_x, scale_y);
    gpu_write(t);
    s_stats.draws++;
    gpu->draw(&st, (int)type, out, count, indices, index_count);
    if (st.z_write) t->ao_scene = 1;
    return t0 ? chain_done(t0, t1, t2) : LX_D3D_OK;
}

uint32_t lx_target_draw(lx_device_t* dev, uint32_t type, uint32_t fvf, uint32_t vertices_va, uint32_t count, const uint16_t* indices,
                        uint32_t index_count) {
    int shaded = vertex_shade_enabled() && vertex_shade_take(vertices_va, count);
    if (shaded && (!B.enabled || indices || fvf != SHADED_FVF || !shade_capable(lx_d3d_gpu()))) shaded = unshade(vertices_va, count);
    s_bs.draws++;
    if (B.enabled) {
        lx_batch_refusal_t why = indices ? LX_BATCH_REFUSE_INDEXED : !takes_records(lx_d3d_gpu()) ? LX_BATCH_REFUSE_RENDERER : LX_BATCH_REFUSES;
        if (why == LX_BATCH_REFUSES) {
            const int sample = (s_chain.draws & (LX_DRAW_CHAIN_SAMPLE - 1u)) == 0;
            const int64_t stamp = sample ? perf_section_begin() : 0;
            const unsigned long long flushes = s_stats.batch_flushes;
            const int64_t r = batch_record(dev, type, fvf, vertices_va, count, shaded, &why);
            s_bs.eligible++;
            if (why == LX_BATCH_REFUSES) s_bs.recorded++;
            if (r >= 0) {
                s_chain.draws++;
                if (sample && flushes == s_stats.batch_flushes && why == LX_BATCH_REFUSES)
                    perf_section_commit(PS_DRAW_RECORD, 0, (perf_section_begin() - stamp) * LX_DRAW_CHAIN_SAMPLE);
                if (why != LX_BATCH_REFUSES) s_bs.refused[why]++;
                return (uint32_t)r;
            }
        }
        s_bs.refused[why]++;
    }
    if (shaded) unshade(vertices_va, count);
    flush_draws_for(LX_BATCH_FLUSH_DIRECT);
    return draw_now(dev, type, fvf, vertices_va, count, indices, index_count);
}

int lx_target_draw_terrain(lx_device_t* dev, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* d) {
    static struct {
        const lx_gpu_ops_t* gpu;
        unsigned generation;
        uint32_t serial;
    } held;
    /* The states the frame's whole mesh was drawn with: a range drawn again over a software polygon takes them. */
    static struct {
        const lx_device_t* dev;
        jpt_render_state_t st;
    } frame;
    target_t* t = dev ? target_of(dev->target) : NULL;
    const lx_gpu_ops_t* gpu;
    jpt_render_state_t st;
    tgpu_run_t action = TGPU_RUN_FRESH;
    lx_surface_view_t v;
    uint32_t rt_w = 0, rt_h = 0;
    int32_t vp[4];
    memset(&v, 0, sizeof v);
    if (!t || !dev->in_scene || !mesh || !d || s_sky_layers || s_sky_drawing) return 0;
    if (d->keep_depth && (frame.dev != dev || !d->materials || d->fan || !copy_of(t, &v))) return 0;
    flush_draws_for(LX_BATCH_FLUSH_DIRECT);
    gpu = begin(t);
    if (!gpu || !gpu->terrain_mesh || !gpu->terrain_draw || !gpu->shade_fog) return 0;
    gpu->target_size(&rt_w, &rt_h);
    if (!rt_w || !rt_h) return 0;
    if (d->fog_slot != JPT_TERRAIN_NO_FOG && d->fog_slot >= vertex_shade_fog.count) return 0;
    if (!d->fan && (held.gpu != gpu || held.generation != gpu->generation() || held.serial != mesh->serial)) {
        held.gpu = NULL;
        if (!gpu->terrain_mesh(mesh)) return 0;
        held.gpu = gpu;
        held.generation = gpu->generation();
        held.serial = mesh->serial;
    }
    viewport_box(dev, t, rt_w, rt_h, vp);
    gpu->scissor(1, vp[0], vp[1], (uint32_t)(vp[2] - vp[0]), (uint32_t)(vp[3] - vp[1]));
    if (d->keep_depth) st = frame.st;
    else state_of(dev, &st);
    if (!d->keep_depth && !d->materials && !d->page && dev->texture[0] >= 0) {
        st.texture_id = texture_for(gpu, dev->texture[0]);
        if (!st.texture_id) return 0;
        st.has_texture = 1;
    }
    if (!d->fan && vertex_shade_fog.count)
        gpu->shade_fog(&vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
    d->scale_x = (float)rt_w / (float)t->w;
    d->scale_y = (float)rt_h / (float)t->h;
    /* As lx_d3d_texture_polygon_prepare: the CPU polygons of the run the game holds locked reach the target first. */
    if (d->keep_depth) {
        action = tgpu_run_action(v.locked, s_polys.target == t, t->inert_lock, s_polys.captured, 1);
        if (action == TGPU_RUN_BUSY) return 0;
        if (action == TGPU_RUN_ADOPT) t->inert_lock = 0;
        if (action == TGPU_RUN_SPLIT) flush_polygon_run(t);
    }
    gpu_write(t);
    const int drawn = gpu->terrain_draw(&st, d);
    if (action != TGPU_RUN_FRESH) begin_polygon_run(t);
    if (!drawn) return 0;
    if (!d->keep_depth && !d->fan && !d->first && d->count == mesh->index_count) {
        frame.dev = dev;
        frame.st = st;
    }
    if (st.z_enable) note_scene_view(vp, rt_w, rt_h);
    if (st.z_write) t->ao_scene = 1;
    s_stats.draws++;
    return 1;
}

int lx_target_draw_meshes(lx_device_t* dev, const jpt_mesh_gpu_store_t* store, jpt_mesh_gpu_draw_t* d) {
    target_t* t = dev ? target_of(dev->target) : NULL;
    const lx_gpu_ops_t* gpu;
    jpt_render_state_t st;
    uint32_t rt_w = 0, rt_h = 0;
    int32_t vp[4];
    if (!d) {
        gpu = lx_d3d_gpu();
        return gpu && gpu->mesh_draw && gpu->shade_fog;
    }
    if (!t || !dev->in_scene || !store || s_sky_layers || s_sky_drawing) return 0;
    if (d->fog_slot != JPT_TERRAIN_NO_FOG && d->fog_slot >= vertex_shade_fog.count) return 0;
    flush_draws_for(LX_BATCH_FLUSH_DIRECT);
    gpu = begin(t);
    if (!gpu || !gpu->mesh_draw || !gpu->shade_fog) return 0;
    gpu->target_size(&rt_w, &rt_h);
    if (!rt_w || !rt_h) return 0;
    viewport_box(dev, t, rt_w, rt_h, vp);
    gpu->scissor(1, vp[0], vp[1], (uint32_t)(vp[2] - vp[0]), (uint32_t)(vp[3] - vp[1]));
    state_of(dev, &st);
    if (dev->texture[0] >= 0) {
        st.texture_id = texture_for(gpu, dev->texture[0]);
        if (!st.texture_id) return 0;
        st.has_texture = 1;
    }
    if (vertex_shade_fog.count)
        gpu->shade_fog(&vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
    d->scale_x = (float)rt_w / (float)t->w;
    d->scale_y = (float)rt_h / (float)t->h;
    gpu_write(t);
    if (!gpu->mesh_draw(&st, store, d)) return 0;
    if (st.z_enable) note_scene_view(vp, rt_w, rt_h);
    if (st.z_write) t->ao_scene = 1;
    s_stats.draws++;
    return 1;
}

uint32_t lx_target_clear(int target_slot, uint32_t count, const int32_t* rects, uint32_t flags, uint32_t color, float z) {
    target_t* t;
    const lx_gpu_ops_t* gpu;
    flush_draws_for(LX_BATCH_FLUSH_CLEAR);
    t = target_of(target_slot);
    gpu = t ? begin(t) : NULL;
    const int clear_color = (flags & LX_D3DCLEAR_TARGET) != 0, clear_depth = (flags & LX_D3DCLEAR_ZBUFFER) != 0;
    uint32_t rt_w = 0, rt_h = 0;
    if (!gpu) return LX_DDERR_GENERIC;
    gpu->target_size(&rt_w, &rt_h);
    if (count == 1 && clear_color && clear_depth) {
        s_frame_clear.held = 1;
        s_frame_clear.slot = target_slot;
        memcpy(s_frame_clear.rect, rects, sizeof s_frame_clear.rect);
        s_frame_clear.color = color;
        s_frame_clear.z = z;
    }
    for (uint32_t i = 0; i < count; i++) {
        const int32_t* r = rects + i * 4u;
        long x = r[0], y = r[1], w = (long)r[2] - r[0], h = (long)r[3] - r[1];
        d3dt_rect_t scaled = d3dt_scale_rect(x, y, w, h, t->w, t->h, rt_w, rt_h);
        if (d3dt_rect_empty(&scaled)) continue;
        if (clear_color && x <= 0 && y <= 0 && x + w >= (long)t->w && y + h >= (long)t->h) {
            tsync_gpu_clear(&t->sync, d3dt_bgra_to_rgb565(color));
            forget_dirty(t);
        } else if (clear_color) {
            gpu_write(t);
        }
        gpu->scissor(1, (int32_t)scaled.left, (int32_t)scaled.top, (uint32_t)(scaled.right - scaled.left),
                     (uint32_t)(scaled.bottom - scaled.top));
        gpu->clear(clear_color, color, clear_depth, z);
        s_stats.clears++;
    }
    gpu->scissor(0, 0, 0, rt_w, rt_h);
    return LX_D3D_OK;
}

unsigned long long lx_d3d_paint_begin(void) {
    flush_draws_for(LX_BATCH_FLUSH_FRAME);
    return s_stats.draws;
}

int lx_d3d_paint_end(unsigned long long draws) {
    const int32_t rect[4] = { s_frame_clear.rect[0], s_frame_clear.rect[1], s_frame_clear.rect[2], s_frame_clear.rect[3] };
    flush_draws_for(LX_BATCH_FLUSH_FRAME);
    if (s_stats.draws == draws || !s_frame_clear.held || !target_of(s_frame_clear.slot)) return 0;
    return lx_target_clear(s_frame_clear.slot, 1, rect, LX_D3DCLEAR_TARGET | LX_D3DCLEAR_ZBUFFER, s_frame_clear.color,
                           s_frame_clear.z) == LX_D3D_OK;
}

/* ---- Flip ---- */

static target_t* chain_target(const int* chain, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        target_t* t = target_of(chain[i]);
        if (t) return t;
    }
    return NULL;
}

int lx_d3d_flip(const int* chain, unsigned count) {
    flush_draws_for(LX_BATCH_FLUSH_FRAME);
    target_t* t = chain_target(chain, count);
    const lx_gpu_ops_t* gpu;
    unsigned acts;
    if (!t || !lx_d3d_gpu()) return 0;
    acts = tsync_present(&t->sync);
    if (!tsync_presents_gpu(&t->sync)) {
        t->ao_scene = 0;
        s_stats.cpu_frames++;
        return 0;
    }
    apply(t, acts, NULL);
    if (s_scene_shown && !s_scene_shown()) {
        apply(t, tsync_gpu_release(&t->sync), NULL);
        forget_dirty(t);
        t->ao_scene = 0;
        s_stats.cpu_frames++;
        return 0;
    }
    gpu = begin(t);
    if (gpu) {
        float tan_half = s_tan_half_height ? s_tan_half_height() : 0.0f;
        gpu->ao_params(t->ao_scene ? s_ao_level : 0, tan_half, t->ao_scene);
    }
    return 1;
}

void lx_d3d_flipped(int front, const int* chain, unsigned count) {
    flush_draws_for(LX_BATCH_FLUSH_FRAME);
    target_t* t = chain_target(chain, count);
    if (!t) return;
    s_front_from_gpu = (t->sync.valid & TSYNC_CPU) ? -1 : front;
    tsync_flipped(&t->sync);
    forget_dirty(t);
    t->ao_scene = 0;
    s_stats.gpu_frames++;
}
