/*
 * Polygons Direct3D cannot take (meshes that are not hardware-able, such as bump-mapped ones) are rasterised by the
 * game into the Direct3D frame through CScreenRenderDWI::DrawPolygon. Every primitive copies the polygon into
 * arvRasterVertices before its walker locks the screen, so each Lock call inside DrawPolygon names the polygon's box.
 */
#include "guest_va.h"
#include "host.h"

#include "gpu_polygons.h"
#include "perf_sections.h"
#include "planar_gradient.h"
#include "stable_terrain.h"
#include "texhw_guest.h"
#include "ddraw/perf_stat.h"

#define DRAW_POLYGON_VA GVA(0x0055F540) /* CScreenRenderDWIT<uint16>::DrawPolygon, vtable 0x0064E760 slot 10 */
#define RASTER_LOCK_VA GVA(0x00503400)  /* CRasterVid::Lock: locks the DirectDraw surface unless already locked */
#define RASTER_SURFACE 0x4Cu        /* CRasterVid: IDirectDrawSurface4* */
/* CRasterWin::Lock (vtable 0x0064DB54) calls CRasterVid::Lock, then moves the pixel pointer by iOffsetPointer: the
 * game's view sits inside the surface, and polygon coordinates are relative to the view. */
#define RASTER_WIN_LOCK_VA GVA(0x00504D20)
#define RASTER_WIN_VTABLE GVA(0x0064DB54)
#define RASTER_WIN_ORIGIN 0x90u
#define RASTER_HEIGHT 0x0Cu
#define RASTER_VERTICES GVA(0x00737438) /* arvRasterVertices: screen X at +0xC and Y at +0x10 */
#define RASTER_VERTEX_COUNT GVA(0x00737EEC)
#define RASTER_VERTEX_SIZE 0x28u
#define MAX_VERTICES 64u
#define BOX_MARGIN 2
#define NO_LIMIT 0x7FFFFFFFL
/* The 1.0.116 address of sub_00555060's 1998 limit (-50.0f in .rdata, read by nothing else). */

/* Primitives whose spans only store pixels (SelfMod 0x00640FE0, 0x006402F0, 0x0063DC60, 0x0063D020 and the flat fill
 * 0x00555450 each write [ebp+edi*2] and never read the screen). Any other primitive reads its box from the GPU. */
static const unsigned k_store_only[] = {
    GVA_ID(0x0057B7B0), /* bump, linear */
    GVA_ID(0x0057DB50), /* bump, perspective */
    GVA_ID(0x005668C0), /* texture, linear */
    GVA_ID(0x00568EF0), /* texture, perspective */
    GVA_ID(0x00563890), /* flat */
};
#define STORE_ONLY_COUNT (sizeof k_store_only / sizeof k_store_only[0])

static recomp_func_t s_draw_lifted, s_lock_lifted, s_store_only_lifted[STORE_ONLY_COUNT];
static int s_installed, s_drawing, s_store_only;
static uint32_t s_polygon_surface; /* the surface the polygon being drawn locked, 0 before its Lock */

/* DrawPolygon's whole cost by the function that locked the screen (0: the polygon went to Direct3D). */
#define COST_SLOTS 24u
static struct {
    uint32_t caller;
    unsigned long long polygons, pixels;
    double ms;
    /* this frame */
    unsigned long long frame_polygons, frame_pixels;
    double frame_ms;
    /* stable gameplay frames, and those over 25 ms */
    unsigned long long gameplay_pixels, slow_frames, slow_polygons, slow_pixels;
    perf_stat_t slow_ms;
} s_cost[COST_SLOTS];
static unsigned long long s_gameplay_frames, s_slow_frames;
static uint32_t s_draw_caller;
static unsigned long long s_draw_pixels;
static double s_qpc_ms;

/* DrawPolygon cost by the polygon's material pointer, with the screen Lock caller that drew it. */
#define KEY_SLOTS 48u
static struct {
    uint32_t key, caller;
    unsigned long long polygons, pixels, frame_polygons, slow_polygons;
    double ms, frame_ms, slow_ms;
} s_key[KEY_SLOTS];
static uint32_t s_draw_key;

static void charge_key(uint32_t key, uint32_t caller, unsigned long long pixels, double ms) {
    unsigned i = 0;
    while (i < KEY_SLOTS - 1 && s_key[i].polygons && s_key[i].key != key) i++;
    s_key[i].key = key;
    s_key[i].caller = caller;
    s_key[i].polygons++;
    s_key[i].pixels += pixels;
    s_key[i].ms += ms;
    s_key[i].frame_polygons++;
    s_key[i].frame_ms += ms;
}

static void charge_polygon(uint32_t caller, unsigned long long pixels, double ms) {
    unsigned i = 0;
    while (i < COST_SLOTS && s_cost[i].polygons && s_cost[i].caller != caller) i++;
    if (i == COST_SLOTS) i = COST_SLOTS - 1;
    s_cost[i].caller = caller;
    s_cost[i].polygons++;
    s_cost[i].pixels += pixels;
    s_cost[i].ms += ms;
    s_cost[i].frame_polygons++;
    s_cost[i].frame_pixels += pixels;
    s_cost[i].frame_ms += ms;
}

void cpu_polygons_frame_end(int gameplay, int slow) {
    s_gameplay_frames += gameplay != 0;
    s_slow_frames += gameplay && slow;
    for (unsigned i = 0; i < KEY_SLOTS && s_key[i].polygons; i++) {
        if (gameplay && slow) {
            s_key[i].slow_polygons += s_key[i].frame_polygons;
            s_key[i].slow_ms += s_key[i].frame_ms;
        }
        s_key[i].frame_polygons = 0;
        s_key[i].frame_ms = 0.0;
    }
    for (unsigned i = 0; i < COST_SLOTS && s_cost[i].polygons; i++) {
        if (gameplay) s_cost[i].gameplay_pixels += s_cost[i].frame_pixels;
        if (gameplay && slow && s_cost[i].frame_polygons) {
            s_cost[i].slow_frames++;
            s_cost[i].slow_polygons += s_cost[i].frame_polygons;
            s_cost[i].slow_pixels += s_cost[i].frame_pixels;
            perf_stat_add(&s_cost[i].slow_ms, s_cost[i].frame_ms);
        }
        s_cost[i].frame_polygons = s_cost[i].frame_pixels = 0;
        s_cost[i].frame_ms = 0.0;
    }
}

static void slow_frame_families_summary(void) {
    char line[1800] = "";
    int n = 0, used[COST_SLOTS] = { 0 };
    for (unsigned k = 0; k < 10; k++) {
        int best = -1;
        for (unsigned i = 0; i < COST_SLOTS; i++)
            if (s_cost[i].slow_frames && !used[i] && (best < 0 || s_cost[i].slow_ms.sum > s_cost[best].slow_ms.sum)) best = (int)i;
        if (best < 0) break;
        used[best] = 1;
        {
            double f = (double)s_cost[best].slow_frames;
            n += _snprintf(line + n, sizeof line - 1 - (size_t)n, "%s%s%08X: %llu frames, %.0f polygons/frame, %.0f "
                           "px/frame, %.2f ms/frame, p95 %.2f", n ? "; " : "",
                           s_cost[best].caller ? "sub_" : "Direct3D batch ", s_cost[best].caller,
                           s_cost[best].slow_frames, s_cost[best].slow_polygons / f, s_cost[best].slow_pixels / f,
                           s_cost[best].slow_ms.sum / f, perf_stat_percentile(&s_cost[best].slow_ms, 0.95));
        }
        if (n < 0 || (size_t)n >= sizeof line - 1) break;
    }
    line[sizeof line - 1] = 0;
    host_log("perf-detail", "slow-frame CPU polygon families (gameplay frames of the [perf] gameplay scope over 25 ms: "
             "%llu of %llu; frames = slow frames the family drew in): %s", s_slow_frames, s_gameplay_frames,
             line[0] ? line : "none");
}

static void materials_summary(void) {
    int used[KEY_SLOTS] = { 0 };
    unsigned long long total = 0;
    for (unsigned i = 0; i < KEY_SLOTS && s_key[i].polygons; i++) total += s_key[i].pixels;
    for (unsigned k = 0; k < 6; k++) {
        int best = -1;
        for (unsigned i = 0; i < KEY_SLOTS && s_key[i].polygons; i++)
            if (!used[i] && (best < 0 || s_key[i].slow_ms > s_key[best].slow_ms)) best = (int)i;
        if (best < 0 || !s_key[best].slow_ms) break;
        used[best] = 1;
        host_log("perf-detail", "CPU polygon material %08X (drawn by sub_%08X): %llu polygons, %.0f px each, "
                 "%.0f ms (%.1f%% of box pixels); in slow frames %llu polygons %.0f ms", s_key[best].key,
                 s_key[best].caller, s_key[best].polygons, (double)s_key[best].pixels / (double)s_key[best].polygons,
                 s_key[best].ms, total ? 100.0 * (double)s_key[best].pixels / (double)total : 0.0,
                 s_key[best].slow_polygons, s_key[best].slow_ms);
    }
}

void cpu_polygons_summary(void) {
    char line[1400] = "";
    int n = 0, used[COST_SLOTS] = { 0 };
    for (unsigned k = 0; k < 10; k++) {
        int best = -1;
        for (unsigned i = 0; i < COST_SLOTS; i++)
            if (s_cost[i].polygons && !used[i] && (best < 0 || s_cost[i].ms > s_cost[best].ms)) best = (int)i;
        if (best < 0) break;
        used[best] = 1;
        n += _snprintf(line + n, sizeof line - 1 - (size_t)n, "%s%s%08X %llu polygons %.0f ms (%.2f us each, %.0f px "
                       "each, %.0f px per gameplay frame)", n ? "; " : "",
                       s_cost[best].caller ? "sub_" : "Direct3D batch, no Lock ", s_cost[best].caller,
                       s_cost[best].polygons, s_cost[best].ms, 1000.0 * s_cost[best].ms / (double)s_cost[best].polygons,
                       (double)s_cost[best].pixels / (double)s_cost[best].polygons,
                       s_gameplay_frames ? (double)s_cost[best].gameplay_pixels / (double)s_gameplay_frames : 0.0);
        if (n < 0 || (size_t)n >= sizeof line - 1) break;
    }
    line[sizeof line - 1] = 0;
    if (line[0]) host_log("perf-detail", "DrawPolygon by screen Lock caller (box pixels): %s", line);
    slow_frame_families_summary();
    materials_summary();
    gpu_polygons_summary();
}

static void store_only(unsigned i) {
    if (g_alias_entry) {
        s_store_only_lifted[i]();
        return;
    }
    s_store_only++;
    s_store_only_lifted[i]();
    s_store_only--;
}

#define BUMP_PRIMITIVE_INDEX 1u
#define TEXTURE_PRIMITIVE_INDEX 3u

static void run_texture_primitive(void) { store_only(TEXTURE_PRIMITIVE_INDEX); }

static void run_bump_primitive(void) { store_only(BUMP_PRIMITIVE_INDEX); }

void gpu_polygons_host_intercept(gpu_polygons_span_fn interceptor) { selfmod_intercept(interceptor); }

gpu_polygon_status_t gpu_polygons_host_prepare(uint32_t surface, const gpu_texture_polygon_t* p) {
    return d3dr_texture_polygon_prepare((void*)ADDR(surface), p);
}

int gpu_polygons_host_draw(uint32_t surface, const gpu_texture_polygon_t* p) {
    return d3dr_texture_polygon((void*)ADDR(surface), p);
}

static int raster_box(long box[4]) {
    float x[MAX_VERTICES], y[MAX_VERTICES];
    uint32_t n = MEM32(RASTER_VERTEX_COUNT);
    if (n < 3 || n > MAX_VERTICES) return 0;
    for (uint32_t i = 0; i < n; i++) {
        x[i] = *(const float*)ADDR(RASTER_VERTICES + i * RASTER_VERTEX_SIZE + 0xC);
        y[i] = *(const float*)ADDR(RASTER_VERTICES + i * RASTER_VERTEX_SIZE + 0x10);
    }
    return cpu_polygon_box(x, y, n, NO_LIMIT, NO_LIMIT, BOX_MARGIN, box);
}

static uint32_t raster_origin(uint32_t raster) {
    return g_cur_func == RASTER_WIN_LOCK_VA && MEM32(raster) == RASTER_WIN_VTABLE ? MEM32(raster + RASTER_WIN_ORIGIN) : 0;
}

static void draw_polygon(void) {
    int64_t begin, end;
    if (g_alias_entry) {
        s_draw_lifted();
        return;
    }
    begin = perf_section_begin();
    planar_gradient_follow(g_ecx);
    gpu_polygons_draw_begin(g_ecx);
    s_draw_caller = 0;
    s_draw_pixels = 0;
    s_draw_key = MEM32(MEM32(g_esp + 4) + 8);
    s_drawing++;
    const uint32_t polygon = MEM32(g_esp + 4), outer_surface = s_polygon_surface;
    texhw_lit_begin(polygon);
    const uint32_t previous = stable_terrain_set_polygon(polygon);
    s_polygon_surface = 0;
    s_draw_lifted();
    stable_terrain_polygon_drawn(polygon, s_polygon_surface);
    s_polygon_surface = outer_surface;
    stable_terrain_set_polygon(previous);
    texhw_lit_end();
    s_drawing--;
    end = perf_section_begin();
    perf_section_commit(PS_CPU_POLYGONS, begin, end);
    charge_polygon(s_draw_caller, s_draw_pixels, (double)(end - begin) * s_qpc_ms);
    if (s_draw_pixels) charge_key(s_draw_key, s_draw_caller, s_draw_pixels, (double)(end - begin) * s_qpc_ms);
}

static void raster_lock(void) {
    long box[4];
    uint32_t raster = g_ecx;
    if (g_alias_entry || !s_drawing) {
        s_lock_lifted();
        return;
    }
    s_polygon_surface = MEM32(raster + RASTER_SURFACE);
    if (gpu_polygons_lock(raster)) {
        g_esp += 4;
        return;
    }
    if (!raster_box(box)) {
        s_lock_lifted();
        return;
    }
    if (!s_draw_caller) {
        s_draw_caller = d3dr_lock_caller();
        s_draw_pixels = (unsigned long long)(box[2] - box[0]) * (unsigned long long)(box[3] - box[1]);
    }
    d3dr_cpu_polygon((void*)ADDR(MEM32(raster + RASTER_SURFACE)), box, raster_origin(raster), !s_store_only);
    s_lock_lifted();
    d3dr_cpu_polygon_done();
}


static void store_only_0(void) { store_only(0); }
static void store_only_1(void) {
    if (g_alias_entry || !s_drawing || !gpu_polygons_primitive(GPU_POLYGONS_BUMP, run_bump_primitive))
        store_only(BUMP_PRIMITIVE_INDEX);
}
static void store_only_2(void) { store_only(2); }
static void store_only_3(void) {
    if (g_alias_entry || !s_drawing || !gpu_polygons_primitive(GPU_POLYGONS_TEXTURE, run_texture_primitive))
        store_only(TEXTURE_PRIMITIVE_INDEX);
}
static void store_only_4(void) { store_only(4); }

void cpu_polygons_install(void) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    s_qpc_ms = 1000.0 / (double)f.QuadPart;
    static const recomp_func_t entries[STORE_ONLY_COUNT] = { store_only_0, store_only_1, store_only_2, store_only_3,
                                                             store_only_4 };
    unsigned known = 0;
    int gradient;
    s_installed = guest_override_install(DRAW_POLYGON_VA, draw_polygon, &s_draw_lifted) &&
                  guest_override_install(RASTER_LOCK_VA, raster_lock, &s_lock_lifted);
    if (!s_installed) return;
    for (unsigned i = 0; i < STORE_ONLY_COUNT; i++)
        if (guest_override_install(GVA_AT(k_store_only[i]), entries[i], &s_store_only_lifted[i])) known++;
    gradient = planar_gradient_install();
    if (!gradient) host_log("renderer", "software polygons: the trapezoid gradient limit was left as the game has it");
    gpu_polygons_init(jpt_active_lift() == JPT_LIFT_116);
    host_log("renderer", "software polygons in Direct3D frames: Locks limited to each polygon's box, %u of %u "
             "store-only primitives known; trapezoid gradients from a triple of at least %.0f px2 at 480 lines, scaled "
             "with the raster's lines (%.0f px2 at 2160)%s", known, (unsigned)STORE_ONLY_COUNT,
             -0.5f * PLANAR_GRADIENT_LIMIT_1998, -0.5f * planar_gradient_limit(2160),
             gradient ? "" : ": not applied to this version");
}
