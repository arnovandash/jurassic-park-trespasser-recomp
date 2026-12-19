#include "gpu_polygons.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest_va.h"
#include "perf_sections.h"
#include "texture_gpu_policy.h"

#define RASTER_SURFACE 0x4Cu /* CRasterVid: IDirectDrawSurface4* */
#define RASTER_WIN_VTABLE GVA(0x0064DB54)
#define RASTER_WIN_ORIGIN 0x90u
#define RASTER_VERTICES GVA(0x00737438) /* arvRasterVertices: screen X at +0xC and Y at +0x10 */
#define RASTER_VERTEX_COUNT GVA(0x00737EEC)
#define RASTER_VERTEX_SIZE 0x28u
#define RASTER_VERTEX_RHW 0x14u
#define K_ONE GVA(0x00645C34)
#define DEPTH_TOWARDS_EYE 1.0025f
#define SCREEN_RENDER_RASTER 0x04u /* CScreenRenderDWI: the raster DrawPolygon draws into */

/* The perspective-textured primitive (feature 0x00568EF0, its walkers sub_005B67E0 and sub_005B5F40) drawn by the GPU.
 * Its setup (sub_0054F2C0) fills the span's inputs before any screen Lock, so the first Lock decides, before any span
 * ran, whether the whole polygon goes to the GPU (Locks skipped, the span 0x0063D020 replaced by its own row loop,
 * which records u/z, v/z and 1/z where the rows start) or wholly to the original CPU path. The primitive reuses its
 * argument slots as locals: it must never run twice for one call. The 1.0.116 addresses below are the span's inputs. */
#define SPAN_TEXTURE_PERSPECTIVE GVA(0x0063D020)
#define SPAN_BUMP_PERSPECTIVE GVA(0x006402F0) /* 16-bit texels; the primitive and its walkers reach no other SelfMod span */
/* The Gouraud-lit primitive (feature 0x00569A20, its walkers sub_005B7960 and sub_005B6E30): pscan + 0xC holds the
 * 16.16 CLUT row, stepped by the row increment's + 0xC and, on a remainder carry, by SHADE_CARRY. */
#define SPAN_GOURAUD_PERSPECTIVE GVA(0x0063E900)
#define GOURAUD_PRIMITIVE GVA(0x00569A20)
#define SHADE_GRADIENT GVA(0x00737F04)
#define SHADE_CARRY GVA(0x007373EC)
#define GOURAUD_MAX_VERTICES 13u /* its trapezoids, two per triangle of a fan at most, fit GPU_POLYGON_SHADES */
#define BUMP_TABLE GVA(0x00737E98)            /* au1SubBumpToIntensity row: 1024 bytes */
#define BUMP_LIGHT_THETA GVA(0x00737410)
#define TEX_TEXELS GVA(0x00737E88)   /* pvTextureBitmap */
#define TEX_CLUT GVA(0x00737F00)     /* 256 screen pixels for this polygon's lighting and fog */
#define TEX_CLAMPED GVA(0x00737F64)  /* non-zero: u, v clamped and v times the row length; else tiled, v << 9 */
#define TEX_UMAX GVA(0x00737408)
#define TEX_VMAX GVA(0x00737EBC)
#define TEX_UMIN GVA(0x0064E6D8)
#define TEX_UMASK GVA(0x006699FC)
#define TEX_TILE_MASK GVA(0x006699F8)
#define TEX_LINE GVA(0x00737F34)
#define TEX_EVEN_ROWS GVA(0x00737F68)
#define TEX_SCREEN_LINE GVA(0x00737EC4)
#define TEX_SUBDIVISION GVA(0x006699F0) /* pixels between two perspective divides; the x gradients are per subdivision */
#define TEX_GRADIENT_U GVA(0x00737EDC)
#define TEX_GRADIENT_V GVA(0x00737430)
#define TEX_GRADIENT_W GVA(0x007373D8)
#define TEX_CARRY_U GVA(0x007373E4)
#define TEX_CARRY_V GVA(0x00737428)
#define TEX_CARRY_W GVA(0x00737EB4)

static uint32_t span_va(unsigned kind) {
    return kind == GPU_POLYGONS_BUMP      ? SPAN_BUMP_PERSPECTIVE
           : kind == GPU_POLYGONS_GOURAUD ? SPAN_GOURAUD_PERSPECTIVE
                                          : SPAN_TEXTURE_PERSPECTIVE;
}
static const char* const k_kind_name[GPU_POLYGONS_KINDS] = { "textured", "bump", "Gouraud" };

typedef struct {
    tgpu_texture_t texture;
    uint32_t texels, clut, bump_table, light_theta;
} span_inputs_t;

static tgpu_session_t s_gpu[GPU_POLYGONS_KINDS];
static gpu_polygon_cost_t s_cost[GPU_POLYGONS_KINDS];
static tgpu_session_t* s_cur;
static unsigned s_cur_kind;
static uint32_t s_screen_render;

static struct {
    int rows, spans;
    float x[2], y[2], a[2][3], gx[3];
    tgpu_trapezoid_t trap[GPU_POLYGON_SHADES];
    int traps;
    span_inputs_t inputs;
    uint32_t iface;
    gpu_texture_polygon_t polygon;
} s_capture;

static float guest_float(uint32_t va) {
    float f;
    memcpy(&f, (const void*)ADDR(va), sizeof f);
    return f;
}

static void store_float(uint32_t va, float f) { memcpy((void*)ADDR(va), &f, sizeof f); }

static void read_span_inputs(span_inputs_t* in) {
    memset(in, 0, sizeof *in);
    in->texture.clamped = MEM32(TEX_CLAMPED) != 0;
    in->texture.umin = guest_float(TEX_UMIN);
    in->texture.umax = guest_float(TEX_UMAX);
    in->texture.vmax = guest_float(TEX_VMAX);
    in->texture.line = MEM32(TEX_LINE);
    in->texture.umask = MEM32(TEX_UMASK);
    in->texture.tile_mask = MEM32(TEX_TILE_MASK);
    in->texels = MEM32(TEX_TEXELS);
    in->clut = MEM32(TEX_CLUT);
    if (s_cur_kind == GPU_POLYGONS_BUMP) {
        in->bump_table = MEM32(BUMP_TABLE);
        in->light_theta = MEM32(BUMP_LIGHT_THETA);
    }
}

static int (*s_depth_tested)(void);

void gpu_polygons_set_depth(int (*tested)(void)) { s_depth_tested = tested; }

float gpu_polygons_vertex_depth(uint32_t index) {
    const float rhw = guest_float(RASTER_VERTICES + index * RASTER_VERTEX_SIZE + RASTER_VERTEX_RHW);
    if (!(rhw > 0.0f && rhw < 1e30f)) return 0.0f;
    return rhw * guest_float(K_ONE) * DEPTH_TOWARDS_EYE;
}

static int read_vertices(gpu_texture_polygon_t* p) {
    uint32_t n = MEM32(RASTER_VERTEX_COUNT);
    if (n < 3 || n > sizeof p->x / sizeof p->x[0]) return 0;
    for (uint32_t i = 0; i < n; i++) {
        p->x[i] = guest_float(RASTER_VERTICES + i * RASTER_VERTEX_SIZE + 0xC);
        p->y[i] = guest_float(RASTER_VERTICES + i * RASTER_VERTEX_SIZE + 0x10);
        if (!(p->x[i] > -1e6f && p->x[i] < 1e6f && p->y[i] > -1e6f && p->y[i] < 1e6f)) return 0;
    }
    p->count = n;
    p->depth_test = s_depth_tested && s_depth_tested();
    for (uint32_t i = 0; i < n && p->depth_test; i++) p->depth_test = (p->depth[i] = gpu_polygons_vertex_depth(i)) > 0.0f;
    return 1;
}

/* Texel bytes: 8-bit texels, or the bump path's 16-bit ones. */
static tgpu_reason_t texture_reason(const span_inputs_t* in, uint32_t* bytes) {
    uint32_t texels;
    if (!in->texels || !in->texture.line) return TGPU_REASON_TEXTURE_INVALID;
    if (!in->clut) return TGPU_REASON_CLUT_INVALID;
    if (MEM32(TEX_EVEN_ROWS) != 0) return TGPU_REASON_ALTERNATE_LINES;
    if ((int32_t)MEM32(TEX_SUBDIVISION) <= 0) return TGPU_REASON_INVALID_SUBDIVISION;
    if (!(texels = tgpu_texture_bytes(&in->texture))) return TGPU_REASON_TEXTURE_UNBOUNDED;
    *bytes = s_cur_kind == GPU_POLYGONS_BUMP ? texels * 2u : texels;
    if (!guest_readable(in->texels, *bytes)) return TGPU_REASON_TEXTURE_UNREADABLE;
    return TGPU_REASON_NONE;
}

/* The CLUT the pixels come from: 256 entries, or the rows the bump table can reach. */
static tgpu_reason_t clut_reason(const span_inputs_t* in, gpu_texture_polygon_t* p) {
    p->clut_entries = TGPU_CLUT_ENTRIES;
    if (s_cur_kind == GPU_POLYGONS_BUMP) {
        if (!in->bump_table || !guest_readable(in->bump_table, TGPU_BUMP_TABLE_BYTES)) return TGPU_REASON_TEXTURE_INVALID;
        p->kind = GPU_POLYGON_BUMP;
        p->bump_table = (const uint8_t*)ADDR(in->bump_table);
        p->light_theta = in->light_theta;
        p->clut_entries = tgpu_bump_clut_entries(p->bump_table);
    }
    if (s_cur_kind == GPU_POLYGONS_GOURAUD) p->kind = GPU_POLYGON_GOURAUD;
    return guest_readable(in->clut, p->clut_entries * 2u) ? TGPU_REASON_NONE : TGPU_REASON_CLUT_INVALID;
}

static tgpu_reason_t renderer_reason(gpu_polygon_status_t status) {
    switch (status) {
    case GPU_POLYGON_READY: return TGPU_REASON_NONE;
    case GPU_POLYGON_BUSY: return TGPU_REASON_RASTER_LOCKED;
    case GPU_POLYGON_NO_RESOURCES: return TGPU_REASON_RESOURCES_UNAVAILABLE;
    default: return TGPU_REASON_TARGET_UNAVAILABLE;
    }
}

/* Everything the GPU draw needs, checked at the polygon's first screen Lock, before any span ran. */
static tgpu_reason_t gpu_preflight(uint32_t raster) {
    span_inputs_t* in = &s_capture.inputs;
    gpu_texture_polygon_t* p = &s_capture.polygon;
    tgpu_reason_t reason;
    if (!s_screen_render || raster != MEM32(s_screen_render + SCREEN_RENDER_RASTER)) return TGPU_REASON_UNSUPPORTED_STATE;
    if (!(s_capture.iface = MEM32(raster + RASTER_SURFACE))) return TGPU_REASON_NO_SURFACE;
    read_span_inputs(in);
    if ((reason = texture_reason(in, &p->texel_bytes)) != TGPU_REASON_NONE) return reason;
    if ((reason = clut_reason(in, p)) != TGPU_REASON_NONE) return reason;
    if (!read_vertices(p) || (s_cur_kind == GPU_POLYGONS_GOURAUD && p->count > GOURAUD_MAX_VERTICES))
        return TGPU_REASON_INVALID_VERTICES;
    p->origin_bytes = MEM32(raster) == RASTER_WIN_VTABLE ? MEM32(raster + RASTER_WIN_ORIGIN) : 0;
    p->clamped = in->texture.clamped;
    p->umin = in->texture.umin;
    p->umax = in->texture.umax;
    p->vmax = in->texture.vmax;
    p->line = in->texture.line;
    p->umask = in->texture.umask;
    p->tile_mask = in->texture.tile_mask;
    p->texels = (const uint8_t*)ADDR(in->texels);
    p->clut = (const uint16_t*)ADDR(in->clut);
    return renderer_reason(gpu_polygons_host_prepare(s_capture.iface, p));
}

static void note_row(int32_t x, int32_t y, const tgpu_scan_t* s) {
    int k = s_capture.rows;
    if (k >= 2 || (k == 1 && (float)y == s_capture.y[0])) return;
    s_capture.x[k] = (float)x;
    s_capture.y[k] = (float)y;
    s_capture.a[k][0] = s->uz;
    s_capture.a[k][1] = s->vz;
    s_capture.a[k][2] = s->wz;
    s_capture.rows++;
}

/* DrawSubtriangle(pscan, pdtri), cdecl: only pscan's edge and pdtri's rows change, as the native loop leaves them. */
static void span_capture(void) {
    uint32_t pscan = MEM32(g_esp + 4), pdtri = MEM32(g_esp + 8), inc = MEM32(pdtri + 0x38) + 0x1C;
    tgpu_scan_t s;
    tgpu_rows_t r;
    tgpu_steps_t d;
    span_inputs_t now;
    tgpu_trapezoid_t* trap = NULL;
    int32_t x0, x1;
    g_esp += 4;
    read_span_inputs(&now);
    if (memcmp(&now, &s_capture.inputs, sizeof now)) tgpu_polygon_unsafe(s_cur);
    if (!s_capture.spans++) {
        float sub = (float)(int32_t)MEM32(TEX_SUBDIVISION);
        s_capture.gx[0] = guest_float(TEX_GRADIENT_U) / sub;
        s_capture.gx[1] = guest_float(TEX_GRADIENT_V) / sub;
        s_capture.gx[2] = guest_float(TEX_GRADIENT_W) / sub;
    }
    s.fx = (int32_t)MEM32(pscan);
    s.rem = (int32_t)MEM32(pscan + 4);
    s.uz = guest_float(pscan + 0x10);
    s.vz = guest_float(pscan + 0x14);
    s.wz = guest_float(pscan + 0x18);
    r.y = (int32_t)MEM32(pdtri);
    r.y_end = (int32_t)MEM32(pdtri + 4);
    r.line = (int32_t)MEM32(pdtri + 8);
    r.len = (int32_t)MEM32(pdtri + 0xC);
    r.dlen = (int32_t)MEM32(pdtri + 0x10);
    d.fx_inc = (int32_t)MEM32(inc);
    d.rem_inc = (int32_t)MEM32(inc + 4);
    d.step[0] = guest_float(inc + 0x10);
    d.step[1] = guest_float(inc + 0x14);
    d.step[2] = guest_float(inc + 0x18);
    d.carry[0] = guest_float(TEX_CARRY_U);
    d.carry[1] = guest_float(TEX_CARRY_V);
    d.carry[2] = guest_float(TEX_CARRY_W);
    d.line_pixels = (int32_t)MEM32(TEX_SCREEN_LINE);
    if (s_cur_kind == GPU_POLYGONS_GOURAUD) {
        if (s_capture.traps < (int)GPU_POLYGON_SHADES) {
            trap = &s_capture.trap[s_capture.traps++];
            memset(trap, 0, sizeof *trap);
            trap->shade_x = (float)((double)(int32_t)MEM32(SHADE_GRADIENT) / 65536.0);
        } else {
            tgpu_polygon_unsafe(s_cur);
        }
        s.shade = (int32_t)MEM32(pscan + 0xC);
        d.shade_inc = (int32_t)MEM32(inc + 0xC);
        d.shade_carry = (int32_t)MEM32(SHADE_CARRY);
        d.carry_at_limit = 1;
    } else {
        s.shade = d.shade_inc = d.shade_carry = d.carry_at_limit = 0;
    }
    do {
        if (tgpu_row_span(&s, &r, &x0, &x1)) {
            note_row(x0, r.y, &s);
            if (trap) tgpu_trapezoid_row(trap, r.y, x0, x1, s.shade);
        }
        tgpu_next_row(&s, &r, &d);
    } while (r.y < r.y_end);
    if (s_cur_kind == GPU_POLYGONS_GOURAUD) MEM32(pscan + 0xC) = (uint32_t)s.shade;
    MEM32(pscan) = (uint32_t)s.fx;
    MEM32(pscan + 4) = (uint32_t)s.rem;
    store_float(pscan + 0x10, s.uz);
    store_float(pscan + 0x14, s.vz);
    store_float(pscan + 0x18, s.wz);
    MEM32(pdtri) = (uint32_t)r.y;
    MEM32(pdtri + 8) = (uint32_t)r.line;
    MEM32(pdtri + 0xC) = (uint32_t)r.len;
}

/* No other SelfMod code is reached by these primitives; anything else would draw through a screen nobody locked. */
static void span_refused(void) {
    g_esp += 4;
    tgpu_polygon_unsafe(s_cur);
}

static recomp_func_t capture_span(uint32_t va) { return va == span_va(s_cur_kind) ? span_capture : span_refused; }

/* The trapezoids that drew rows, from the plane's origin, and the CLUT rows they reach; 0 when the CLUT is unreadable. */
static int shade_polygon(gpu_texture_polygon_t* p) {
    int32_t last = 0;
    uint32_t bytes;
    p->shades = 0;
    for (int i = 0; i < s_capture.traps; i++) {
        const tgpu_trapezoid_t* t = &s_capture.trap[i];
        int32_t row;
        if (!t->rows) continue;
        tgpu_trapezoid_shade(t, p->plane[3][0], p->plane[3][1], p->shade[p->shades++]);
        if ((row = tgpu_trapezoid_last_row(t)) > last) last = row;
    }
    p->clut_entries = tgpu_shade_clut_entries(last, 1);
    bytes = p->clut_entries * 2u;
    if (!guest_readable(MEM32(TEX_CLUT), bytes)) p->clut_entries = tgpu_shade_clut_entries(last, 0);
    return p->shades && guest_readable(MEM32(TEX_CLUT), p->clut_entries * 2u);
}

static int draw_captured_polygon(void) {
    gpu_texture_polygon_t* p = &s_capture.polygon;
    int k = s_capture.rows > 1;
    tgpu_plane_t plane;
    if (!s_capture.rows) return 1;
    tgpu_plane(&plane, s_capture.x[0], s_capture.y[0], s_capture.a[0], s_capture.x[k], s_capture.y[k], s_capture.a[k],
               s_capture.gx);
    for (int i = 0; i < 3; i++) {
        p->plane[0][i] = plane.u[i];
        p->plane[1][i] = plane.v[i];
        p->plane[2][i] = plane.w[i];
    }
    p->plane[3][0] = plane.origin_x;
    p->plane[3][1] = plane.origin_y;
    p->plane[3][2] = 0.0f;
    if (p->kind == GPU_POLYGON_GOURAUD && !shade_polygon(p)) return 0;
    return gpu_polygons_host_draw(s_capture.iface, p);
}

int gpu_polygons_lock(uint32_t raster) {
    tgpu_mode_t mode;
    if (!s_cur || s_cur->mode == TGPU_OFF) return 0;
    mode = s_cur->mode;
    if (mode == TGPU_PENDING) {
        memset(&s_capture, 0, sizeof s_capture);
        mode = tgpu_polygon_lock(s_cur, gpu_preflight(raster));
        if (mode == TGPU_GPU) gpu_polygons_host_intercept(capture_span);
    }
    return mode == TGPU_GPU;
}

int gpu_polygons_primitive(unsigned kind, recomp_func_t primitive) {
    tgpu_session_t* session;
    int gpu, drawn, outcome;
    int64_t begin;
    if (kind >= GPU_POLYGONS_KINDS || !s_gpu[kind].enabled || s_cur) return 0;
    session = &s_gpu[kind];
    begin = perf_section_begin();
    s_cur = session;
    s_cur_kind = kind;
    tgpu_polygon_begin(session);
    primitive();
    gpu = session->mode == TGPU_GPU;
    if (gpu) gpu_polygons_host_intercept(NULL);
    drawn = gpu && !session->unsafe && draw_captured_polygon();
    s_cur = NULL;
    outcome = gpu ? (drawn ? GPU_OUTCOME_GPU : GPU_OUTCOME_DROPPED) : session->mode == TGPU_PENDING ? GPU_OUTCOME_MEMORY : GPU_OUTCOME_CPU_LOCKED;
    if (tgpu_polygon_end(session, drawn))
        host_log("renderer", "GPU %s polygon path disabled after unsafe state, falling back to CPU for subsequent "
                 "polygons (%d spans, %d rows)", k_kind_name[kind], s_capture.spans, s_capture.rows);
    s_cost[kind].polygons[outcome]++;
    s_cost[kind].ms[outcome] += perf_section_ms(begin, perf_section_begin());
    return 1;
}

void gpu_polygons_cost(unsigned kind, gpu_polygon_cost_t* out) {
    if (kind < GPU_POLYGONS_KINDS) *out = s_cost[kind];
    else memset(out, 0, sizeof *out);
}

void gpu_polygons_draw_begin(uint32_t screen_render) { s_screen_render = screen_render; }

void gpu_polygons_init(int lift_116) {
    const char* flag = getenv("JPT_GPU_POLYGONS");
    const char* bump_flag = getenv("JPT_GPU_BUMP");
    int on = lift_116 && !(flag && flag[0] == '0');
    tgpu_session_init(&s_gpu[GPU_POLYGONS_TEXTURE], on);
    tgpu_session_init(&s_gpu[GPU_POLYGONS_BUMP], on && !(bump_flag && bump_flag[0] == '0'));
    tgpu_session_init(&s_gpu[GPU_POLYGONS_GOURAUD], on);
    s_cur = NULL;
    s_screen_render = 0;
    memset(s_cost, 0, sizeof s_cost);
}

static void session_summary(const char* name, const tgpu_session_t* s, const gpu_polygon_cost_t* cost) {
    char reasons[320] = "";
    int n = 0;
    for (unsigned i = 1; i < TGPU_REASON_COUNT; i++)
        if (s->reason[i] && n >= 0 && (size_t)n < sizeof reasons - 1)
            n += snprintf(reasons + n, sizeof reasons - 1 - (size_t)n, "%s%s %llu", n ? ", " : "", tgpu_reason_name((tgpu_reason_t)i),
                          s->reason[i]);
    reasons[sizeof reasons - 1] = 0;
    host_log("renderer", "%s: GPU %llu, CPU fallback %llu, dropped %llu%s; fallback reasons: %s", name, s->gpu, s->cpu,
             s->dropped, s->disabled_after_failure ? " (GPU path disabled after unsafe state)"
                                                   : s->enabled ? "" : " (GPU path off)", reasons[0] ? reasons : "none");
    {
        static const char* const outcome[GPU_OUTCOMES] = { "drawn by the GPU", "drawn by the CPU after a screen Lock",
                                                         "raster in memory (no screen Lock)", "GPU draw dropped" };
        char line[360] = "";
        size_t used = 0;
        for (unsigned i = 0; i < GPU_OUTCOMES && used < sizeof line; i++)
            if (cost->polygons[i])
                used += (size_t)snprintf(line + used, sizeof line - used, "%s%s: %llu polygons, %.2f ms in all, %.1f us each", used ? "; " : "",
                                         outcome[i], cost->polygons[i], cost->ms[i], cost->ms[i] * 1000.0 / (double)cost->polygons[i]);
        if (used) host_log("renderer", "%s: wall time inside DrawPolygon by outcome: %s", name, line);
    }
}

void gpu_polygons_summary(void) {
    session_summary("perspective-textured polygons (sub_00568EF0, sub_005B67E0)", &s_gpu[GPU_POLYGONS_TEXTURE], &s_cost[GPU_POLYGONS_TEXTURE]);
    session_summary("bump polygons (sub_0057DB50, sub_005D66F0, sub_005D5E70)", &s_gpu[GPU_POLYGONS_BUMP], &s_cost[GPU_POLYGONS_BUMP]);
    session_summary("Gouraud-lit polygons (sub_00569A20, sub_005B7960, sub_005B6E30)", &s_gpu[GPU_POLYGONS_GOURAUD],
                    &s_cost[GPU_POLYGONS_GOURAUD]);
}
