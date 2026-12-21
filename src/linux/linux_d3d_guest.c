/* What the Direct3D renderer needs from the lifted game, as ce_graphics.c, cpu_polygons.c and vk_win_policy.c take it on Windows: the
 * sky's draws, the water's rows, the level's fog colour, who locks the screen, and the box of a polygon the game rasterises. */
#include <string.h>

#include "ce_effects.h"
#include "early_transparent.h"
#include "engine_mode.h"
#include "frame_metrics.h"
#include "game_text_platform.h"
#include "gpu_polygons.h"
#include "guest_abi.h"
#include "guest_features.h"
#include "host_policy.h"
#include "jpt_level_session.h"
#include "jpt_render_queue.h"
#include "linux_d3d.h"
#include "linux_features.h"
#include "linux_gdi32.h"
#include "linux_spine.h"
#include "mesh_draw.h"
#include "perf_sections.h"
#include "planar_gradient.h"
#include "polygon_partition.h"
#include "scene_options.h"
#include "sky_layers.h"
#include "stable_terrain.h"
#include "texhw_guest.h"
#include "water_kernels.h"
#include "jpt_mesh.h"
#include "recomp_types.h"

#define SKY_DRAW_D3D GVA(0x005242C0)
#define SKY_FOG_HIGH 0x2Cu
#define SKY_FOG_LOW 0x30u
#define SKY_HEIGHT 0x44u
#define SKY_SCROLL_U 0x48u
#define SKY_SCROLL_V 0x4Cu
#define CAMERA_POSITION GVA(0x00732978)

#define UPLOAD_POLYGONS_VA GVA(0x0055A4E0)
#define DRAW_POLYGON_VA GVA(0x0055F540)
#define RASTER_LOCK_VA GVA(0x00503400)
#define RASTER_WIN_LOCK_VA GVA(0x00504D20)
#define RASTER_WIN_LOCK_THUNK GVA(0x00504D40)
#define RASTER_WIN_VTABLE GVA(0x0064DB54)
#define RASTER_SURFACE 0x4Cu
#define RASTER_WIN_ORIGIN 0x90u
#define RASTER_VERTICES GVA(0x00737438)
#define RASTER_VERTEX_COUNT GVA(0x00737EEC)
#define RASTER_VERTEX_SIZE 0x28u
#define RASTER_VERTEX_X 0xCu
#define RASTER_VERTEX_Y 0x10u
#define MAX_VERTICES 64u
#define BOX_MARGIN 2
#define NO_LIMIT 0x7FFFFFFFL

static recomp_func_t s_sky_lifted, s_draw_lifted, s_lock_lifted;
static int s_drawing, s_store_only, s_gpu_polygons;
static uint32_t s_polygon_surface; /* the surface the polygon being drawn locked, 0 before its Lock */
static uint32_t s_polygon_family;  /* the function that locked the screen for the polygon's CPU drawing, 0 before */
static uint64_t s_polygon_pixels;

static float rdf(uint32_t va) { return *(const float*)ADDR(va); }

/* thiscall, no arguments. */
static void sky_draw(void) {
    uint32_t sky = g_ecx;
    float p[5];
    if (g_alias_entry || !sky || !guest_readable(sky + SKY_FOG_HIGH, SKY_SCROLL_V + 4 - SKY_FOG_HIGH) ||
        !guest_readable(CAMERA_POSITION, 12)) {
        s_sky_lifted();
        return;
    }
    if (sky_layers_ready()) {
        sky_layers_begin(sky);
        lx_d3d_sky_layers(1);
        s_sky_lifted();
        lx_d3d_sky_layers(0);
        sky_layers_end(sky);
        return;
    }
    p[0] = rdf(CAMERA_POSITION) * FX_SKY_UV_PER_METRE + FX_SKY_U_OFFSET + rdf(sky + SKY_SCROLL_U);
    p[1] = rdf(CAMERA_POSITION + 4) * FX_SKY_UV_PER_METRE + rdf(sky + SKY_SCROLL_V);
    p[2] = (rdf(sky + SKY_HEIGHT) - rdf(CAMERA_POSITION + 8)) * FX_SKY_UV_PER_METRE;
    p[3] = rdf(sky + SKY_FOG_LOW);
    p[4] = rdf(sky + SKY_FOG_HIGH);
    lx_d3d_sky_begin(p);
    s_sky_lifted();
    lx_d3d_sky_end();
}

static void water_texel(uintptr_t texel, double right, double below) {
    fx_water_store(texel, right, below);
    lx_d3d_water_row();
}

static uint32_t lock_caller(void) {
    const uint32_t wrappers[] = { RASTER_LOCK_VA, RASTER_WIN_LOCK_VA, RASTER_WIN_LOCK_THUNK };
    uint32_t caller = g_cur_func, found;
    if (caller != RASTER_LOCK_VA && caller != RASTER_WIN_LOCK_VA && caller != RASTER_WIN_LOCK_THUNK) return caller;
    found = icall_ring_caller(g_icall_trace, g_icall_from, g_icall_trace_idx, ICALL_TRACE_SIZE, wrappers, 3);
    return found ? found : caller;
}

static int raster_box(long box[4], lx_polygon_shape_t* shape) {
    float x[MAX_VERTICES], y[MAX_VERTICES];
    uint32_t n = MEM32(RASTER_VERTEX_COUNT);
    if (n < 3 || n > MAX_VERTICES) return 0;
    for (uint32_t i = 0; i < n; i++) {
        x[i] = rdf(RASTER_VERTICES + i * RASTER_VERTEX_SIZE + RASTER_VERTEX_X);
        y[i] = rdf(RASTER_VERTICES + i * RASTER_VERTEX_SIZE + RASTER_VERTEX_Y);
    }
    shape->count = n <= LX_POLYGON_VERTICES && lx_d3d_polygon_depth() ? n : 0;
    for (uint32_t i = 0; i < shape->count; i++) {
        shape->x[i] = x[i];
        shape->y[i] = y[i];
        shape->depth[i] = gpu_polygons_vertex_depth(i);
    }
    return cpu_polygon_box(x, y, n, NO_LIMIT, NO_LIMIT, BOX_MARGIN, box);
}

static void draw_polygon(void) {
    if (g_alias_entry) {
        s_draw_lifted();
        return;
    }
    const int64_t begin = perf_section_begin();
    planar_gradient_follow(g_ecx);
    gpu_polygons_draw_begin(g_ecx);
    s_drawing++;
    const uint32_t polygon = MEM32(g_esp + 4), outer_surface = s_polygon_surface, outer_family = s_polygon_family;
    const uint64_t outer_pixels = s_polygon_pixels;
    texhw_lit_begin(polygon);
    const uint32_t previous = stable_terrain_set_polygon(polygon);
    s_polygon_surface = s_polygon_family = 0;
    s_polygon_pixels = 0;
    s_draw_lifted();
    stable_terrain_polygon_drawn(polygon, s_polygon_surface);
    s_polygon_surface = outer_surface;
    stable_terrain_set_polygon(previous);
    texhw_lit_end();
    s_drawing--;
    if (!s_drawing) mesh_draw_polygon_drawn(polygon);
    const int64_t end = perf_section_begin();
    perf_section_commit(PS_CPU_POLYGONS, begin, end);
    if (s_polygon_family) fm_cpu_polygon(s_polygon_family, s_polygon_pixels, perf_section_ms(begin, end));
    s_polygon_family = outer_family;
    s_polygon_pixels = outer_pixels;
}

/* A regular transparent polygon drawn before the depth sort, wrapped as draw_polygon wraps the sort's Direct3D draws. */
static int draw_early(uint32_t polygon, void* ctx) {
    uint32_t drawn = 0, previous;
    int ok;
    (void)ctx;
    texhw_lit_begin(polygon);
    previous = stable_terrain_set_polygon(polygon);
    ok = guest_call_keep(EARLY_TRANSPARENT_DRAW, EARLY_TRANSPARENT_RENDERER, &polygon, 1, &drawn);
    stable_terrain_polygon_drawn(polygon, 0);
    stable_terrain_set_polygon(previous);
    texhw_lit_end();
    return ok && (drawn & 0xFFu);
}

static recomp_func_t s_draw_polygons_lifted;

static void draw_polygons(void) {
    const int whole = !g_alias_entry;
    s_draw_polygons_lifted();
    if (whole) mesh_draw_list_drawn();
}

static int install_draw_polygons(void) {
    uint32_t va = 0;
    return guest_read32(MESH_DRAW_SCREEN_VTABLE + MESH_DRAW_DRAW_POLYGONS_SLOT, &va) && va &&
           guest_override_install(va, draw_polygons, &s_draw_polygons_lifted);
}

/* The polygons of the meshes offered since the last list that the game kept, for the frame budget's growth. */
static void count_game_meshes(void) {
    static unsigned long long s_counted;
    mesh_draw_stats_t d;
    unsigned long long left = 0;
    mesh_draw_stats(&d);
    for (unsigned i = MESH_DRAW_FIRST; i < MESH_DRAW_OUTCOMES; ++i) left += d.outcome_polygons[i];
    if (left > s_counted) fm_count(FM_GAME_MESH_POLYGONS, left - s_counted);
    s_counted = left;
}

static void flush_meshes(uint32_t list) {
    uint32_t frame = 0;
    guest_read32(GVA(0x006648F4), &frame);
    count_game_meshes();
    mesh_draw_flush(list, frame, jpt_session_world_generation());
}

#define CONTEXT_LIGHTS 0x3Cu
#define SETTINGS_LIGHTING 0x20000u
#define TEXTURE_PAL_CLUT 0x2Cu
#define PAL_CLUT_CLUT 0x08u
#define LIGHTS_POSITIONAL 0x10u /* CLightList::bIsPositional() */
#define LIGHTS_PER_FRAME 4096u

typedef struct {
    const jpt_mesh_t* mesh;
    const jpt_mesh_layout_t* layout;
    uint32_t lights, vertices, polygons;
} host_light_t;

static uint32_t s_light_scratch, s_light_frame, s_light_spent;

static int copy_presence(uint32_t to, uint32_t from) {
    for (uint32_t i = 0; i < 32u; i += 4u) {
        uint32_t v;
        if (!guest_read32(from + i, &v) || !guest_write32(to + i, v)) return 0;
    }
    return 1;
}

/* What CRenderShape does first with lighting on (0x0051B5B7): the shape's world and camera presences, made once, and
 * the light list put in the object's space. */
static int shape_light_context(uint32_t context, uint32_t shape, uint32_t lights, uint32_t* state) {
    uint32_t a, b, flags, word, made = 0, held;
    if (!guest_read32(context, &a) || !guest_read32(a, &b) || !guest_read32(b, &flags) || !(flags & SETTINGS_LIGHTING) ||
        !guest_read32(shape, &word))
        return 0;
    *state = flags;
    if (!(word & 0xFF00u)) {
        uint32_t args[3];
        if (!guest_write32(shape, word |= 0x100u) || !guest_call(MESH_SHAPE_WORLD, shape, NULL, 0, 0, &made) ||
            !guest_read32(shape + 0x48u, &held))
            return 0;
        args[0] = s_light_scratch, args[1] = held, args[2] = made;
        if (!guest_call(MESH_PRESENCE_COMPOSE, 0, args, 3, 1, &made) || !copy_presence(shape + 0x24u, made)) return 0;
    }
    if (!(word & 0xFFu)) {
        if (!guest_write32(shape, word | 1u) || !guest_read32(shape + 0x44u, &held) ||
            !guest_call(MESH_PRESENCE_CAMERA, held, &s_light_scratch, 1, 0, &made) || !copy_presence(shape + 4u, made))
            return 0;
    }
    {
        const uint32_t args[2] = { shape + 4u, shape + 0x24u };
        return guest_call(MESH_LIGHTS_SET_CONTEXT, lights, args, 2, 0, NULL);
    }
}

static float host_light(void* ctx, uint32_t polygon, uint32_t corner) {
    const host_light_t* h = (const host_light_t*)ctx;
    const jpt_mesh_layout_t* L = h->layout;
    const jpt_mesh_polygon_t* p = &h->mesh->polygons[polygon];
    const uint32_t index = h->mesh->corners[p->first + (corner == UINT32_MAX ? 0u : corner)];
    const uint32_t vertex = h->vertices + index * L->vertex_stride, face = h->polygons + polygon * L->polygon_stride;
    uint32_t args[3], pal, texture = h->mesh->surfaces[p->surface].texture;
    if (!texture || !guest_read32(vertex + L->vertex_point, &args[0]) || !guest_read32(texture + TEXTURE_PAL_CLUT, &pal) || !pal ||
        !guest_read32(pal + PAL_CLUT_CLUT, &args[2]) || !args[2])
        return -1.0f;
    args[1] = corner == UINT32_MAX ? face + L->polygon_plane : vertex + L->vertex_normal;
    if (!guest_call(MESH_LIGHTS_GET, h->lights, args, 3, 0, NULL)) return -1.0f;
    return (float)fp_pop_ring();
}

static uint32_t light_instance(uint32_t context, uint32_t shape, const jpt_mesh_t* mesh, jpt_mesh_lighting_t* lighting,
                               int again) {
    host_light_t h;
    jpt_mesh_light_scene_t scene;
    guest_regs_t regs;
    uint32_t frame = 0, lit = 0;
    guest_read32(GVA(0x006648F4), &frame);
    if (frame != s_light_frame) s_light_frame = frame, s_light_spent = 0;
    if (!context || !shape || s_light_spent >= LIGHTS_PER_FRAME || !s_light_scratch)
        return 0;
    memset(&h, 0, sizeof h);
    h.mesh = mesh;
    h.layout = jpt_mesh_layout((unsigned)jpt_active_lift());
    if (!h.layout || !guest_read32(context + CONTEXT_LIGHTS, &h.lights) || !h.lights ||
        !guest_read32(mesh->mesh + h.layout->vertices + 4u, &h.vertices) || !guest_read32(mesh->mesh + h.layout->polygons + 4u, &h.polygons))
        return 0;
    guest_regs_save(&regs);
    if (shape_light_context(context, shape, h.lights, &scene.state)) {
        const uint32_t budget = LIGHTS_PER_FRAME - s_light_spent;
        uint32_t asked = 0, positional = 0;
        guest_read32(h.lights + LIGHTS_POSITIONAL, &positional);
        scene.positional = positional != 0;
        lit = again ? (uint32_t)jpt_mesh_lighting_relight(lighting, mesh, host_light, &h, budget, &asked)
                    : jpt_mesh_lighting_compute(lighting, mesh, host_light, &h, &scene, budget, &asked);
        s_light_spent += asked + 1u;
    }
    guest_regs_restore(&regs);
    return lit;
}

static void raster_lock(void) {
    uint32_t raster = g_ecx, origin;
    long box[4];
    lx_polygon_shape_t shape;
    if (g_alias_entry || !s_drawing) {
        s_lock_lifted();
        return;
    }
    s_polygon_surface = MEM32(raster + RASTER_SURFACE);
    if (gpu_polygons_lock(raster)) {
        g_esp += 4;
        return;
    }
    if (!raster_box(box, &shape)) {
        s_lock_lifted();
        return;
    }
    origin = g_cur_func == RASTER_WIN_LOCK_VA && MEM32(raster) == RASTER_WIN_VTABLE ? MEM32(raster + RASTER_WIN_ORIGIN) : 0;
    fm_count(FM_CPU_POLYGONS, 1);
    fm_count(FM_CPU_POLYGON_PIXELS, (uint64_t)(box[2] - box[0]) * (uint64_t)(box[3] - box[1]));
    if (!s_polygon_family) {
        s_polygon_family = lock_caller();
        s_polygon_pixels = (uint64_t)(box[2] - box[0]) * (uint64_t)(box[3] - box[1]);
    }
    {
        const int64_t begin = perf_section_begin();
        lx_d3d_cpu_polygon(MEM32(raster + RASTER_SURFACE), box, origin, !s_store_only, &shape);
        s_lock_lifted();
        lx_d3d_cpu_polygon_done();
        perf_section_commit(PS_RASTER_LOCK, begin, perf_section_begin());
    }
}

/* The primitives whose spans only store pixels (cpu_polygons.c). */
#define STORE_ONLY_COUNT 6
static const unsigned k_store_only[STORE_ONLY_COUNT] = {
    GVA_ID(0x0057B7B0), GVA_ID(0x0057DB50), GVA_ID(0x005668C0), GVA_ID(0x00568EF0), GVA_ID(0x00563890), GVA_ID(0x00569A20),
};
static recomp_func_t s_store_only_lifted[STORE_ONLY_COUNT];

static void store_only(int i) {
    if (g_alias_entry) {
        s_store_only_lifted[i]();
        return;
    }
    s_store_only++;
    s_store_only_lifted[i]();
    s_store_only--;
}

#define BUMP_PRIMITIVE_INDEX 1
#define TEXTURE_PRIMITIVE_INDEX 3
#define GOURAUD_PRIMITIVE_INDEX 5

static void run_bump_primitive(void) { store_only(BUMP_PRIMITIVE_INDEX); }
static void run_texture_primitive(void) { store_only(TEXTURE_PRIMITIVE_INDEX); }
static void run_gouraud_primitive(void) { store_only(GOURAUD_PRIMITIVE_INDEX); }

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
static void store_only_5(void) {
    if (g_alias_entry || !s_drawing || !gpu_polygons_primitive(GPU_POLYGONS_GOURAUD, run_gouraud_primitive))
        store_only(GOURAUD_PRIMITIVE_INDEX);
}

void gpu_polygons_host_intercept(gpu_polygons_span_fn interceptor) { lx_spine_intercept_selfmod(interceptor); }

gpu_polygon_status_t gpu_polygons_host_prepare(uint32_t surface, const gpu_texture_polygon_t* p) {
    const gpu_polygon_status_t status = lx_d3d_texture_polygon_prepare(surface, p);
    if (status != GPU_POLYGON_READY) fm_count(FM_CPU_FALLBACKS, 1);
    return status;
}

int gpu_polygons_host_draw(uint32_t surface, const gpu_texture_polygon_t* p) {
    const int drawn = lx_d3d_texture_polygon(surface, p);
    fm_count(drawn ? FM_GPU_POLYGONS : FM_CPU_FALLBACKS, 1);
    return drawn;
}

static int scene_shown(void) {
    guest_ui_view_t v;
    return guest_ui_probe(&v) && v.ui == GUEST_UI_GAMEPLAY;
}

static recomp_func_t s_upload_lifted;
static struct {
    lx_thread_t* thread;
    int active, started, ran_out;
    uint32_t tick;
    int64_t start_ns;
    double budget_ms;
} s_upload;

/* The x86 host's upload window (texture_streaming.c): the game's time limit is read on the performance counter, not in
 * GetTickCount's 15.6 ms steps. */
uint32_t lx_d3d_upload_tick(uint32_t now) {
    double spent;
    if (!s_upload.active || lx_thread_current() != s_upload.thread) return now;
    spent = (double)(jpt_rq_now_ns() - s_upload.start_ns) / 1e6;
    if (!s_upload.started) {
        s_upload.started = 1;
        s_upload.tick = now;
    }
    if (spent > s_upload.budget_ms) s_upload.ran_out = 1;
    return engine_upload_clock(s_upload.tick, spent, s_upload.budget_ms);
}

static void upload_polygons(void) {
    const uint32_t count = g_alias_entry ? 0 : GUEST_ARG(0), polygons = g_alias_entry ? 0 : GUEST_ARG(1);
    if (g_alias_entry) {
        s_upload_lifted();
        return;
    }
    const int64_t section = perf_section_begin();
    s_upload.budget_ms = engine_upload_budget_ms(s_upload.ran_out);
    s_upload.thread = lx_thread_current();
    s_upload.start_ns = jpt_rq_now_ns();
    s_upload.started = s_upload.ran_out = 0;
    s_upload.active = engine_limits_modern();
    s_upload_lifted();
    s_upload.active = 0;
    texhw_tag_polygons(count, polygons, lx_d3d_texture_override);
    perf_section_end(PS_TEXTURE_UPLOADS, section);
}

void texture_streaming_log(void) {
    if (s_upload_lifted && engine_limits_modern())
        host_log("graphics", "  texture uploads: up to %.0f ms per frame, %.0f ms right after a frame that left textures for later "
                 "(the game's %u ms in GetTickCount steps of 15.6 ms)",
                 ENGINE_UPLOAD_BUDGET_MS, ENGINE_UPLOAD_BACKLOG_MS, ENGINE_UPLOAD_MS_ORIGINAL);
}

static void early_phase(int on) {
    mesh_draw_early_phase(on);
    lx_d3d_early_cutout(on);
}

static void install_polygons(void) {
    static const recomp_func_t entries[STORE_ONLY_COUNT] = { store_only_0, store_only_1, store_only_2, store_only_3, store_only_4,
                                                             store_only_5 };
    if (!guest_override_install(DRAW_POLYGON_VA, draw_polygon, &s_draw_lifted) ||
        !guest_override_install(RASTER_LOCK_VA, raster_lock, &s_lock_lifted)) {
        host_log("host", "warning: the game's software polygons could not be hooked: each one reads the whole screen back");
        return;
    }
    for (int i = 0; i < STORE_ONLY_COUNT; i++) guest_override_install(GVA_AT(k_store_only[i]), entries[i], &s_store_only_lifted[i]);
    if (!planar_gradient_install()) host_log("host", "software polygons: the trapezoid gradient limit was left as the game has it");
    gpu_polygons_init(jpt_active_lift() == JPT_LIFT_116);
    gpu_polygons_set_depth(lx_d3d_polygon_depth);
    mesh_draw_set_depth_tested(lx_d3d_polygon_depth);
    stable_terrain_set_depth_tested(lx_d3d_polygon_depth);
    s_gpu_polygons = 1;
    early_transparent_install(draw_early);
    mesh_draw_install(polygon_partition_lifted != NULL);
    s_light_scratch = mesh_draw_enabled() ? guest_persist(0x40u) : 0;
    s_light_frame = s_light_spent = 0;
    mesh_draw_set_gpu(mesh_draw_enabled() ? lx_d3d_draw_meshes : NULL);
    polygon_partition_meshes = mesh_draw_enabled() ? flush_meshes : NULL;
    polygon_partition_early = early_phase;
    mesh_draw_set_lighter(mesh_draw_enabled() ? light_instance : NULL);
    mesh_draw_set_late(mesh_draw_enabled() && install_draw_polygons());
    lx_d3d_device_created = mesh_draw_enabled() ? mesh_draw_device_restored : NULL;
    lx_d3d_texture_picture = mesh_draw_enabled() ? mesh_draw_finest_picture : NULL;
    mesh_draw_set_cutout(lx_d3d_early_cutout);
    if (mesh_draw_enabled()) geometry_guest_render_hook();
}

void lx_d3d_guest_install(const jpt_config_t* cfg) {
    if (!lx_d3d_hardware()) return;
    s_drawing = s_store_only = s_gpu_polygons = 0;
    lx_d3d_configure_effects(cfg->water_refraction, cfg->enhanced_sky, cfg->ambient_occlusion);
    lx_d3d_set_fog_sync(scene_fog_color);
    lx_d3d_set_view(scene_shown, widescreen_view_tan_half_height);
    lx_d3d_set_lock_caller(lock_caller);
    lx_d3d_set_text_drawing(game_text_drawing);
    lx_gdi_set_draw_sink(lx_d3d_text_box);
    water_rows_observer = water_texel;
    sky_layers_install(lx_d3d_sky_free);
    if (!water_rows_lifted) host_log("host", "warning: the water's rows are not hooked: water refraction is not available");
    if (!guest_override_install(SKY_DRAW_D3D, sky_draw, &s_sky_lifted))
        host_log("host", "warning: the sky's Direct3D draw could not be hooked: Enhanced sky is not available");
    install_polygons();
    memset(&s_upload, 0, sizeof s_upload);
    if (!guest_override_install(UPLOAD_POLYGONS_VA, upload_polygons, &s_upload_lifted))
        host_log("host", "warning: the texture uploads could not be hooked: the game keeps its tick-stepped upload limit");
}

void lx_d3d_guest_remove(void) {
    early_transparent_install(NULL);
    polygon_partition_meshes = NULL;
    polygon_partition_early = NULL;
    lx_d3d_device_created = NULL;
    lx_d3d_texture_picture = NULL;
    mesh_draw_set_cutout(NULL);
    lx_d3d_early_cutout(0);
    mesh_draw_set_lighter(NULL);
    mesh_draw_set_late(0);
    mesh_draw_set_gpu(NULL);
    mesh_draw_install(0);
    s_light_scratch = 0;
    if (s_gpu_polygons) gpu_polygons_summary();
    gpu_polygons_set_depth(NULL);
    mesh_draw_set_depth_tested(NULL);
    stable_terrain_set_depth_tested(NULL);
    s_gpu_polygons = 0;
    gpu_polygons_host_intercept(NULL);
    water_rows_observer = NULL;
    lx_d3d_set_fog_sync(NULL);
    lx_d3d_set_view(NULL, NULL);
    lx_d3d_set_lock_caller(NULL);
    lx_d3d_set_text_drawing(NULL);
    lx_gdi_set_draw_sink(NULL);
}
