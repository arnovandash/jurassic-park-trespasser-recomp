/* Direct3D 6 on Linux, called through its guest COM objects the way the game calls it and drawn into a recorder instead of a GPU:
 * the vtables against Microsoft's d3d.h (order and stack size of every method), HRESULTs and guest writes, the device's life, the
 * states and draws (fog, textures, water, sky), and the picture the CPU and the GPU share. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ce_effects.h"
#include "ddraw/d3d_translate.h"
#include "ddraw/target_sync.h"
#include "ddraw/texture_park.h"
#include "frame_metrics.h"
#include "gpu_polygons.h"
#include "jpt_lit.h"
#include "jpt_sync.h"
#include "jpt_texhw.h"
#include "jpt_worker_pool.h"
#include "linux_d3d.h"
#include "linux_d3d_internal.h"
#include "linux_replay.h"
#include "linux_vulkan.h"
#ifdef _WIN32
#include "linux_d3d11.h"
#endif
#include "perf_sections.h"
#include "linux_ddraw.h"
#include "linux_gdi32.h"
#include "linux_user32.h"
#include "linux_win32_harness.h"
#include "resource_workers.h"
#include "temp_tree.h"
#include "terrain_fixture.h"
#include "test_profile.h"
#include "texhw_fixture.h"
#include "text_layer.h"
#include "vertex_shade.h"
#include "vertex_shade_cases.h"

#define W 640u
#define H 480u
#define RT_W 1280u
#define RT_H 960u
#define OK 0u
#define INVALIDPARAMS 0x80070057u
#define UNSUPPORTED 0x80004001u
#define E_NOINTERFACE 0x80004002u
#define SCENE_IN_SCENE 0x887602F8u
#define SCENE_NOT_IN_SCENE 0x887602F9u
#define VIEWPORTHASNODEVICE 0x88760306u
#define NOCURRENTVIEWPORT 0x88760307u
#define VIEWPORTDATANOTSET 0x88760305u
#define INVALIDCAPS 0x88760064u
#define CANNOTATTACH 0x8876000Au
#define FVF_TLVERTEX 0x1C4u
#define TEXTURE_SYSTEM 0x1800u
#define TEXTURE_VIDEO 0x5000u
#define ZBUFFER_CAPS 0x24000u
#define FAN 6u

enum { D3_RELEASE = 2, D3_ENUMDEVICES = 3, D3_CREATEVIEWPORT = 6, D3_CREATEDEVICE = 8, D3_ENUMZ = 10, D3_EVICT = 11 };
enum { DV_QI = 0, DV_ADDREF = 1, DV_RELEASE = 2, DV_GETCAPS = 3, DV_ADDVIEWPORT = 5, DV_ENUMTEX = 8, DV_BEGIN = 9, DV_END = 10, DV_GETD3D = 11,
       DV_SETVIEWPORT = 12, DV_GETVIEWPORT = 13, DV_SETTARGET = 14, DV_GETTARGET = 15, DV_GETRS = 21, DV_SETRS = 22, DV_SETTRANSFORM = 25,
       DV_GETTRANSFORM = 26, DV_DRAW = 28, DV_DRAWINDEXED = 29, DV_GETTEXTURE = 37, DV_SETTEXTURE = 38, DV_GETTSS = 39, DV_SETTSS = 40,
       DV_VALIDATE = 41 };
enum { VP_RELEASE = 2, VP_GET2 = 16, VP_SET2 = 17, VP_CLEAR2 = 20 };
enum { TX_RELEASE = 2, TX_LOAD = 5 };
enum { DD_QI = 0, DD_RELEASE = 2, DD_CREATESURFACE = 6, DD_GETCAPS = 11, DD_SETCOOP = 20, DD_SETMODE = 21 };
enum { S_QI = 0, S_RELEASE = 2, S_ADDATTACHED = 3, S_BLT = 5, S_DELATTACHED = 8, S_FLIP = 11, S_GETATTACHED = 12, S_GETDC = 17, S_LOCK = 25,
       S_RELEASEDC = 26, S_SETCOLORKEY = 29, S_UNLOCK = 32 };
enum { RS_ZENABLE = 7, RS_ZWRITE = 14, RS_ALPHATEST = 15, RS_SRCBLEND = 19, RS_DESTBLEND = 20, RS_ALPHABLEND = 27, RS_FOGENABLE = 28, RS_SPECULAR = 29,
       RS_FOGCOLOR = 34, RS_FOGTABLEMODE = 35, RS_ZBIAS = 47 };

/* ---- the recorder ---- */

#define MAX_TEX 64
static struct {
    int available, open_ok;
    unsigned generation, begins;
    unsigned draws, clears, overlays, opaque_overlays, reads, last_reads, creates, updates, partials, destroys, waves, sky, ao;
    jpt_render_state_t state;
    jpt_render_vertex_t v[8];
    uint32_t count, index_count, wave_slot, wave_w;
    int prim, scissor[5];
    uint32_t clear_argb;
    int clear_depth, refuse_depth;
    float clear_z;
    unsigned depth_overlays;
    float wave0, bounds[4], sky_params[5];
    jpt_render_rect_t overlay, dirty;
    uint32_t overlay_texel, desc_w, desc_levels, desc_key;
    const uint8_t* unused;
    int ao_level, ao_gameplay, has_waves, alive[MAX_TEX];
    uint32_t texel0[MAX_TEX];
    uint16_t scene;
    unsigned seq, overlay_seq, poly_seq, poly_prepares, poly_draws, guest_draws;
    gpu_texture_polygon_t poly;
    uint32_t guest_fvf;
    const void* guest_vertices;
    unsigned tl_draws;
    float tl_scale[2];
    int log, in_tl;
    unsigned dead_draws;
    uint64_t hash;
    unsigned long long tris;
    unsigned guest_seq, update_seq, destroy_seq;
} G;

static int g_available(void) { return G.available; }
static int g_begin(uint32_t w, uint32_t h) {
    (void)w, (void)h;
    G.begins++;
    return G.open_ok;
}
static void g_size(uint32_t* w, uint32_t* h) { *w = RT_W, *h = RT_H; }
static int g_mips(void) { return 1; }
static uint64_t g_create(const jpt_render_tex_desc_t* d, const void* p) {
    uint64_t id = ++G.creates;
    G.desc_w = d->width, G.desc_levels = d->mip_levels, G.desc_key = d->has_colorkey ? d->colorkey_lo : 0xFFFFFFFFu;
    if (id < MAX_TEX) G.alive[id] = 1, memcpy(&G.texel0[id], p, 4);
    return id;
}
static int g_update(uint64_t id, const jpt_render_tex_desc_t* d, const void* p, const jpt_render_rect_t* r) {
    G.updates++;
    G.update_seq = ++G.seq;
    G.desc_w = d->width, G.desc_levels = d->mip_levels;
    if (id < MAX_TEX && !r) memcpy(&G.texel0[id], p, 4);
    if (r) G.partials++, G.dirty = *r;
    return 1;
}
static int g_alive(uint64_t id) { return id < MAX_TEX && G.alive[id]; }
static void g_destroy(uint64_t id) {
    G.destroys++;
    G.destroy_seq = ++G.seq;
    if (id < MAX_TEX) G.alive[id] = 0;
}
static void g_scissor(int on, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    G.scissor[0] = on, G.scissor[1] = x, G.scissor[2] = y, G.scissor[3] = (int)w, G.scissor[4] = (int)h;
}
static int g_draw(const jpt_render_state_t* s, int prim, const jpt_render_vertex_t* v, uint32_t n, const uint16_t* ix, uint32_t ixn) {
    (void)ix;
    G.draws++;
    G.state = *s, G.prim = prim, G.count = n, G.index_count = ixn;
    memcpy(G.v, v, (n < 8 ? n : 8) * sizeof *v);
    return 1;
}
static void log_fold(const void* data, size_t bytes) {
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < bytes; i++) G.hash = (G.hash ^ p[i]) * 1099511628211ull;
}

static void log_triangle(const jpt_render_state_t* s, const uint8_t* v, uint32_t a, uint32_t b, uint32_t c) {
    const uint32_t at[3] = { a, b, c };
    log_fold(s, sizeof *s);
    log_fold(G.scissor, sizeof G.scissor);
    if (G.in_tl) log_fold(G.tl_scale, sizeof G.tl_scale);
    for (int k = 0; k < 3; k++) {
        const uint8_t* q = v + (size_t)at[k] * 32u;
        log_fold(q, 20);
        log_fold(q + 24, 8);
    }
    G.tris++;
}

static void log_guest_draw(const jpt_render_state_t* s, int prim, const void* v, uint32_t n, const uint16_t* ix, uint32_t ixn) {
    uint32_t wide[3u * 256u];
    const uint8_t* bytes = (const uint8_t*)v;
    if (ix) {
        for (uint32_t i = 0; i + 2 < ixn; i += 3) log_triangle(s, bytes, ix[i], ix[i + 1], ix[i + 2]);
        return;
    }
    {
        const unsigned count = prim == 6 ? d3dt_fan_indices(0, n, wide) : prim == 5 ? d3dt_strip_indices(0, n, wide) : d3dt_list_indices(0, n, wide);
        for (unsigned i = 0; i + 2 < count; i += 3) log_triangle(s, bytes, wide[i], wide[i + 1], wide[i + 2]);
    }
}

static int g_draw_guest(const jpt_render_state_t* s, int prim, uint32_t fvf, const void* v, uint32_t n, const uint16_t* ix,
                        uint32_t ixn) {
    G.guest_draws++;
    G.guest_seq = ++G.seq;
    if (s->has_texture && !g_alive(s->texture_id)) G.dead_draws++;
    if (G.log) log_guest_draw(s, prim, v, n, ix, ixn);
    G.state = *s, G.prim = prim, G.count = n, G.index_count = ixn, G.guest_fvf = fvf, G.guest_vertices = v;
    return 1;
}
static int g_draw_tl(const jpt_render_state_t* s, int prim, const jpt_render_vertex_t* v, uint32_t n, const uint16_t* ix,
                     uint32_t ixn, float scale_x, float scale_y) {
    G.tl_draws++;
    G.guest_seq = ++G.seq;
    if (s->has_texture && !g_alive(s->texture_id)) G.dead_draws++;
    G.tl_scale[0] = scale_x, G.tl_scale[1] = scale_y;
    if (G.log) {
        G.in_tl = 1;
        log_guest_draw(s, prim, v, n, ix, ixn);
        G.in_tl = 0;
    }
    G.state = *s, G.prim = prim, G.count = n, G.index_count = ixn, G.guest_vertices = v;
    return 1;
}
static void g_clear(int color, uint32_t argb, int depth, float z) {
    (void)color;
    G.clears++;
    G.clear_argb = argb, G.clear_depth = depth, G.clear_z = z;
}
static void g_select(uint32_t slot) { G.wave_slot = slot; }
static void g_water(float s, float m, const float b[4], const float* waves, uint32_t w, uint32_t h) {
    (void)s, (void)m, (void)h;
    memcpy(G.bounds, b, sizeof G.bounds);
    G.has_waves = waves != NULL;
    G.wave_w = w;
    if (waves) G.waves++, G.wave0 = waves[0];
}
static void g_sky(const float s[5]) {
    G.sky++;
    memcpy(G.sky_params, s, sizeof G.sky_params);
}
static void g_ao(int level, float t, int gameplay) {
    (void)t;
    G.ao++;
    G.ao_level = level, G.ao_gameplay = gameplay;
}
static int g_read(const jpt_render_rect_t* box, uint32_t w, uint32_t h, uint16_t* out, size_t pitch) {
    (void)w, (void)h;
    G.reads++;
    for (uint32_t y = 0; y < box->h; y++)
        for (uint32_t x = 0; x < box->w; x++) out[y * pitch + x] = G.scene;
    return 1;
}
static int g_read_last(uint16_t* out, uint32_t w, uint32_t h, size_t pitch) {
    G.last_reads++;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) out[y * pitch + x] = 0x1111;
    return 1;
}
static uint32_t s_overlay_texels[W * H];
static void keep_overlay(const uint32_t* texels, size_t pitch, const jpt_render_rect_t* box) {
    G.overlay_seq = ++G.seq;
    G.overlay = *box;
    for (uint32_t y = 0; y < box->h; y++) memcpy(s_overlay_texels + (size_t)y * box->w, texels + y * pitch, box->w * 4u);
}
static uint32_t overlay_at(int32_t x, int32_t y) {
    const int32_t col = x - G.overlay.x, row = y - G.overlay.y;
    if (col < 0 || row < 0 || col >= (int32_t)G.overlay.w || row >= (int32_t)G.overlay.h) return 0;
    return s_overlay_texels[(uint32_t)row * G.overlay.w + (uint32_t)col];
}
static int g_overlay(const uint32_t* bgra, size_t pitch, const jpt_render_rect_t* box, uint32_t w, uint32_t h, int opaque) {
    (void)w, (void)h;
    G.overlays++;
    keep_overlay(bgra, pitch, box);
    G.opaque_overlays += opaque != 0;
    G.overlay_texel = bgra[0];
    return 1;
}
static int g_overlay_depth(const uint32_t* packed, size_t pitch, const jpt_render_rect_t* box, uint32_t w, uint32_t h) {
    (void)w, (void)h;
    if (G.refuse_depth) return 0;
    G.depth_overlays++;
    keep_overlay(packed, pitch, box);
    return 1;
}
static unsigned g_generation(void) { return G.generation; }
static gpu_polygon_status_t g_poly_prepare(const gpu_texture_polygon_t* p) {
    G.poly_prepares++;
    G.poly = *p;
    return GPU_POLYGON_READY;
}
static int g_poly_draw(const gpu_texture_polygon_t* p) {
    G.poly_draws++;
    G.poly_seq = ++G.seq;
    G.poly = *p;
    return 1;
}

static const lx_gpu_ops_t k_ops = { "Recorder", g_available, g_begin, g_size, g_mips, g_create, g_update, g_alive, g_destroy, g_scissor, g_draw,
                                    g_clear, g_select, g_water, g_sky, g_ao, g_read, g_read_last, g_overlay, g_generation,
                                    g_poly_prepare, g_poly_draw, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
static const lx_gpu_ops_t k_guest_ops = { "Guest vertices", g_available, g_begin, g_size, g_mips, g_create, g_update, g_alive, g_destroy,
                                          g_scissor, g_draw, g_clear, g_select, g_water, g_sky, g_ao, g_read, g_read_last, g_overlay,
                                          g_generation, g_poly_prepare, g_poly_draw, NULL, g_draw_guest, NULL, NULL, NULL, NULL, NULL,
                                          NULL, NULL, NULL };
static const lx_gpu_ops_t k_tl_ops = { "Guest D3DTLVERTEX", g_available, g_begin, g_size, g_mips, g_create, g_update, g_alive, g_destroy,
                                       g_scissor, g_draw, g_clear, g_select, g_water, g_sky, g_ao, g_read, g_read_last, g_overlay,
                                       g_generation, g_poly_prepare, g_poly_draw, NULL, NULL, g_draw_tl, NULL, NULL, NULL, NULL, NULL,
                                       NULL, NULL };

/* ---- helpers ---- */

static uint32_t s_hwnd, s_dd, s_dd4, s_d3d, s_dev, s_vp, s_front, s_back, s_z;
static uint32_t s_out, s_at;

static uint32_t scratch(uint32_t bytes) {
    uint32_t va = s_at;
    s_at += (bytes + 15u) & ~15u;
    return va;
}

static uint32_t guid(uint32_t d1, uint16_t d2, uint16_t d3, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f, uint8_t g, uint8_t h) {
    uint8_t v[16] = { 0 };
    const uint8_t tail[8] = { a, b, c, d, e, f, g, h };
    uint32_t at = scratch(16);
    memcpy(v, &d1, 4), memcpy(v + 4, &d2, 2), memcpy(v + 6, &d3, 2), memcpy(v + 8, tail, 8);
    gp_copy_out(at, v, sizeof v);
    return at;
}

static uint32_t iid_d3d3(void) { return guid(0xBB223240, 0xE72B, 0x11D0, 0xA9, 0xB4, 0x00, 0xAA, 0x00, 0xC0, 0x99, 0x3E); }
static uint32_t iid_tex2(void) { return guid(0x93281502, 0x8CF8, 0x11D0, 0x89, 0xAB, 0x00, 0xA0, 0xC9, 0x05, 0x41, 0x29); }
static uint32_t iid_dd4(void) { return guid(0x9C59509A, 0x39BD, 0x11D1, 0x8C, 0x4A, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5); }
static uint32_t iid_surface4(void) { return guid(0x0B2B8630, 0xAD35, 0x11D0, 0x8E, 0xA6, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B); }
static uint32_t iid_hal(void) { return guid(0x84E63DE0, 0x46AA, 0x11CF, 0x81, 0x6F, 0x00, 0x00, 0xC0, 0x20, 0x15, 0x6E); }

static uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* DDSURFACEDESC2 */
static uint32_t desc4(uint32_t flags, uint32_t caps, uint32_t w, uint32_t h, uint32_t back, uint32_t pf_flags, uint32_t bits, uint32_t r, uint32_t g, uint32_t b,
                      uint32_t a) {
    uint32_t d[31] = { 0 }, at = scratch(124);
    d[0] = 124, d[1] = flags, d[2] = h, d[3] = w, d[5] = back;
    d[18] = 32, d[19] = pf_flags, d[21] = bits, d[22] = r, d[23] = g, d[24] = b, d[25] = a, d[26] = caps;
    gp_copy_out(at, d, sizeof d);
    return at;
}

static uint32_t texture(uint32_t caps, uint32_t w, uint32_t h) {
    com(s_dd4, DD_CREATESURFACE, 4, desc4(0x1007u, caps, w, h, 0, 0x41u, 16, 0x0F00, 0x00F0, 0x000F, 0xF000), s_out, 0u);
    return rd(s_out);
}

static uint32_t texture_face(uint32_t surface) {
    return com(surface, S_QI, 3, iid_tex2(), s_out) == OK ? rd(s_out) : 0;
}

static uint32_t lock(uint32_t surface, uint32_t* pitch) {
    uint32_t d[31] = { 124 }, at = scratch(124);
    gp_copy_out(at, d, sizeof d);
    if (com(surface, S_LOCK, 5, 0u, at, 1u, 0u) != OK) return 0;
    if (pitch) *pitch = rd(at + 16);
    return rd(at + 36);
}

static uint16_t* pixels(uint32_t va, uint32_t bytes) { return (uint16_t*)gm_ptr_checked(va, bytes, 1); }

static void write_texel(uint32_t surface, uint32_t x, uint32_t y, uint16_t value) {
    uint32_t pitch = 0, va = lock(surface, &pitch);
    *pixels(va + y * pitch + x * 2, 2) = value;
    com(surface, S_UNLOCK, 2, 0u);
}

static uint32_t vertices(float x, float y, float z, uint32_t diffuse, uint32_t specular) {
    uint32_t at = scratch(4 * 32);
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t v[8] = { f2u(x + (i == 1 || i == 2 ? 100.0f : 0.0f)), f2u(y + (i >= 2 ? 100.0f : 0.0f)), f2u(z), f2u(0.5f), diffuse, specular, f2u(0.25f), f2u(0.75f) };
        gp_copy_out(at + i * 32, v, sizeof v);
    }
    return at;
}

static uint32_t draw(void) { return com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, vertices(10, 20, 0.5f, 0x80FF0000u, 0x40112233u), 4u, 0x1Cu); }
static void state(uint32_t which, uint32_t value) { CHECK(com(s_dev, DV_SETRS, 3, which, value) == OK, "SetRenderState(%u, %u)", which, value); }
static void blend(int on) { state(RS_ALPHABLEND, (uint32_t)on), state(RS_SRCBLEND, 5), state(RS_DESTBLEND, 6); }
static uint32_t clear_all(uint32_t color) {
    uint32_t at = scratch(16), r[4] = { 0, 0, W, H };
    gp_copy_out(at, r, sizeof r);
    return com(s_vp, VP_CLEAR2, 7, 1u, at, 3u, color, f2u(0.0f), 0u);
}

/* ---- A. the ABI ---- */

static const char* const k_golden[LX_D3D_INTERFACES] = {
    /* IDirect3D3 */
    "QueryInterface/3 AddRef/1 Release/1 EnumDevices/3 CreateLight/3 CreateMaterial/3 CreateViewport/3 FindDevice/3 CreateDevice/5 "
    "CreateVertexBuffer/5 EnumZBufferFormats/4 EvictManagedTextures/1 ",
    /* IDirect3DDevice3 */
    "QueryInterface/3 AddRef/1 Release/1 GetCaps/3 GetStats/2 AddViewport/2 DeleteViewport/2 NextViewport/4 EnumTextureFormats/3 BeginScene/1 "
    "EndScene/1 GetDirect3D/2 SetCurrentViewport/2 GetCurrentViewport/2 SetRenderTarget/3 GetRenderTarget/2 Begin/4 BeginIndexed/6 Vertex/2 "
    "Index/2 End/2 GetRenderState/3 SetRenderState/3 GetLightState/3 SetLightState/3 SetTransform/3 GetTransform/3 MultiplyTransform/3 "
    "DrawPrimitive/6 DrawIndexedPrimitive/8 SetClipStatus/2 GetClipStatus/2 DrawPrimitiveStrided/6 DrawIndexedPrimitiveStrided/8 "
    "DrawPrimitiveVB/6 DrawIndexedPrimitiveVB/6 ComputeSphereVisibility/6 GetTexture/3 SetTexture/3 GetTextureStageState/4 "
    "SetTextureStageState/4 ValidateDevice/2 ",
    /* IDirect3DViewport3 */
    "QueryInterface/3 AddRef/1 Release/1 Initialize/2 GetViewport/2 SetViewport/2 TransformVertices/5 LightElements/3 SetBackground/2 "
    "GetBackground/3 SetBackgroundDepth/2 GetBackgroundDepth/3 Clear/4 AddLight/2 DeleteLight/2 NextLight/4 GetViewport2/2 SetViewport2/2 "
    "SetBackgroundDepth2/2 GetBackgroundDepth2/3 Clear2/7 ",
    /* IDirect3DTexture2 */
    "QueryInterface/3 AddRef/1 Release/1 GetHandle/3 PaletteChanged/3 Load/2 ",
};
static const char* const k_interface[LX_D3D_INTERFACES] = { "IDirect3D3::", "IDirect3DDevice3::", "IDirect3DViewport3::", "IDirect3DTexture2::" };

static void test_vtables(void) {
    for (int k = 0; k < LX_D3D_INTERFACES; k++) {
        unsigned n = 0;
        const lx_d3d_method_t* m = lx_d3d_methods((lx_d3d_interface_t)k, &n);
        uint32_t vtable = lx_d3d_vtable((lx_d3d_interface_t)k);
        char text[2048] = "";
        size_t at = 0, prefix = strlen(k_interface[k]);
        for (unsigned i = 0; i < n; i++) {
            CHECK(!strncmp(m[i].name, k_interface[k], prefix), "%s is named after its interface", m[i].name);
            at += (size_t)snprintf(text + at, sizeof text - at, "%s/%d ", m[i].name + prefix, m[i].argc);
        }
        CHECK(!strcmp(text, k_golden[k]), "%s methods, order and stack size are d3d.h's:\n%s", k_interface[k], text);
        CHECK(vtable == lx_d3d_vtable((lx_d3d_interface_t)k), "one vtable per interface");
        for (unsigned i = 0; i < n; i++) {
            uint32_t entry = rd(vtable + 4 * i), esp = g_stack + 0x8000, before = esp, eax = 0, edx = 0;
            CHECK(ht_name(entry) && !strcmp(ht_name(entry), m[i].name), "slot %u of %s is %s (%s)", i, k_interface[k], m[i].name, ht_name(entry) ? ht_name(entry) : "?");
            for (int a = 0; a <= m[i].argc; a++) gp_write_u32(esp + 4 * (uint32_t)a, 0);
            CHECK(ht_invoke(entry, &esp, &eax, &edx) && esp - before == 4u * (uint32_t)(m[i].argc + 1), "%s pops its %d arguments (%u bytes)", m[i].name, m[i].argc,
                  esp - before);
            if (!m[i].fn) CHECK(eax == UNSUPPORTED, "%s is refused, never a false success (0x%08X)", m[i].name, eax);
            else if (i == 1 || i == 2) CHECK(eax == 0, "%s of no object counts nothing", m[i].name);
            else CHECK((int32_t)eax < 0, "%s on no object fails (0x%08X)", m[i].name, eax);
        }
    }
}

static void test_essential_slots(void) {
    static const struct {
        lx_d3d_interface_t which;
        unsigned slot;
        const char* name;
    } k[] = {
        { LX_D3D_DEVICE3, 9, "IDirect3DDevice3::BeginScene" },       { LX_D3D_DEVICE3, 10, "IDirect3DDevice3::EndScene" },
        { LX_D3D_DEVICE3, 22, "IDirect3DDevice3::SetRenderState" },  { LX_D3D_DEVICE3, 28, "IDirect3DDevice3::DrawPrimitive" },
        { LX_D3D_DEVICE3, 29, "IDirect3DDevice3::DrawIndexedPrimitive" }, { LX_D3D_DEVICE3, 38, "IDirect3DDevice3::SetTexture" },
        { LX_D3D_DEVICE3, 40, "IDirect3DDevice3::SetTextureStageState" }, { LX_D3D_VIEWPORT3, 17, "IDirect3DViewport3::SetViewport2" },
        { LX_D3D_VIEWPORT3, 20, "IDirect3DViewport3::Clear2" },      { LX_D3D_TEXTURE2, 5, "IDirect3DTexture2::Load" },
        { LX_D3D_DIRECT3D3, 8, "IDirect3D3::CreateDevice" },         { LX_D3D_DIRECT3D3, 10, "IDirect3D3::EnumZBufferFormats" },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        unsigned n;
        const lx_d3d_method_t* m = lx_d3d_methods(k[i].which, &n);
        CHECK(k[i].slot < n && m[k[i].slot].fn && !strcmp(m[k[i].slot].name, k[i].name), "slot %u is %s and is implemented", k[i].slot, k[i].name);
    }
}

/* ---- B. without a GPU, and the device's life ---- */

static void make_window(void) {
    uint32_t wc[10] = { 8, FAKE_WNDPROC, 0, 0, 0x00400000u, 0, 0, 0, 0, 0 }, name = scratch(32), at = scratch(64);
    wc[9] = put_string(name, "D3dTest");
    gp_copy_out(at, wc, sizeof wc);
    U32(RegisterClassA, 1, at);
    s_hwnd = U32(CreateWindowExA, 12, 0u, name, put_string(scratch(16), "d3d"), 0x90080000u, 0u, 0u, W, H, 0u, 0u, 0x00400000u, 0u);
}

static int g_mesh_unused(const jpt_render_state_t* st, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw) {
    (void)st, (void)store, (void)draw;
    return 0;
}

static void g_fog_unused(const float* tables, const float* params, uint32_t count) { (void)tables, (void)params, (void)count; }

static void test_draws_meshes(void) {
    lx_gpu_ops_t ops = k_ops;
    const int available = G.available;
    ops.shade_fog = g_fog_unused;
    lx_d3d_set_gpu(&ops);
    CHECK(!lx_d3d_draws_meshes(), "a renderer with no mesh_draw leaves the meshes to the processor");
    ops.mesh_draw = g_mesh_unused;
    lx_d3d_set_gpu(&ops);
    CHECK(lx_d3d_draws_meshes(), "one with mesh_draw and shade_fog draws them");
    G.available = 0;
    CHECK(!lx_d3d_draws_meshes(), "not while it is unavailable");
    G.available = available;
    ops.shade_fog = NULL;
    lx_d3d_set_gpu(&ops);
    CHECK(!lx_d3d_draws_meshes(), "nor without shade_fog");
    lx_d3d_set_gpu(&k_ops);
}

static void test_software(void) {
    uint32_t out = scratch(16), caps = scratch(380);
    CHECK(DDC(DirectDrawCreate, 3, 0u, out, 0u) == OK, "DirectDrawCreate");
    s_dd = rd(out);
    CHECK(com(s_dd, DD_QI, 3, iid_dd4(), out) == OK, "IDirectDraw4");
    s_dd4 = rd(out);
    CHECK(!lx_d3d_hardware() && com(s_dd, DD_QI, 3, iid_d3d3(), out) == E_NOINTERFACE && rd(out) == 0, "no Direct3D without a GPU renderer");
    gp_write_u32(caps, 380);
    CHECK(com(s_dd4, DD_GETCAPS, 3, caps, 0u) == OK && !(rd(caps + 4) & 1u) && rd(caps + 56) == 0 && !(rd(caps + 364) & 0x2000u), "and no 3D caps");
    CHECK(com(s_dd, DD_SETCOOP, 3, s_hwnd, 0x11u) == OK && com(s_dd, DD_SETMODE, 4, W, H, 16u) == OK, "640x480x16");
    CHECK(com(s_dd4, DD_CREATESURFACE, 4, desc4(0x1007u, ZBUFFER_CAPS, W, H, 0, 0x400u, 16, 0, 0xFFFF, 0, 0), out, 0u) == INVALIDCAPS, "and no z-buffer");
    G.available = G.open_ok = 1;
    CHECK(!lx_d3d_hardware() && !lx_d3d_draws_meshes(), "still none: no operations are installed");
    lx_d3d_set_gpu(&k_ops);
    CHECK(lx_d3d_hardware(), "a GPU renderer offers Direct3D");
    test_draws_meshes();
}

static void test_device(void) {
    uint32_t out = scratch(16), caps = scratch(380), hal = scratch(252), hel = scratch(252), vp_data = scratch(44), d[11], zcaps = scratch(16);
    lx_d3d_stats_t st;
    gp_write_u32(caps, 380);
    CHECK(com(s_dd4, DD_GETCAPS, 3, caps, 0u) == OK && (rd(caps + 4) & 1u) && rd(caps + 56) == 0x600u && (rd(caps + 364) & 0x23000u) == 0x23000u, "3D, z-buffer and texture caps");
    CHECK(com(s_dd4, DD_QI, 3, iid_d3d3(), out) == OK, "IDirect3D3");
    s_d3d = rd(out);
    CHECK(com(s_d3d, 0, 3, iid_dd4(), out) == OK && rd(out) == s_dd4 && com(s_dd4, DD_RELEASE, 1) > 0, "the DirectDraw object behind it");
    g_fake_enum_count = 0;
    CHECK(com(s_d3d, D3_ENUMZ, 4, 0u, FAKE_ENUMCB, 0u) == OK && g_fake_enum_count == 2 && g_fake_enum_first_dword[0] == 16 && g_fake_enum_first_dword[1] == 24,
          "EnumZBufferFormats calls back with 16 and 24 bits (%u)", g_fake_enum_count);
    CHECK(com(s_d3d, D3_ENUMZ, 4, 0u, 0u, 0u) == INVALIDPARAMS, "and wants a callback");
    g_fake_enum_device[0] = 0;
    CHECK(com(s_d3d, D3_ENUMDEVICES, 3, FAKE_ENUMDEVICE, 0x77u) == OK && g_fake_enum_device[0] == 1 && g_fake_enum_device[1] == 252 &&
              (g_fake_enum_device[2] & 0x80000u) && g_fake_enum_device[3] == 0x77u && g_fake_enum_device[4] == 252,
          "EnumDevices calls back once with a hardware device of 252-byte descriptions");
    CHECK(com(s_dd4, DD_CREATESURFACE, 4, desc4(0x21u, 0x2218u, 0, 0, 1, 0, 0, 0, 0, 0, 0), out, 0u) == OK, "the primary chain (3DDEVICE)");
    s_front = rd(out);
    gp_write_u32(zcaps, 4);
    CHECK(com(s_front, S_GETATTACHED, 3, zcaps, out) == OK, "the back buffer");
    s_back = rd(out);
    CHECK(com(s_dd4, DD_CREATESURFACE, 4, desc4(0x1007u, ZBUFFER_CAPS, 320, 240, 0, 0x400u, 16, 0, 0xFFFF, 0, 0), out, 0u) == OK, "a small z-buffer");
    s_z = rd(out);
    CHECK(com(s_back, S_ADDATTACHED, 2, s_z) == CANNOTATTACH && com(s_z, S_RELEASE, 1) == 0, "of another size does not attach");
    CHECK(com(s_dd4, DD_CREATESURFACE, 4, desc4(0x1007u, ZBUFFER_CAPS, W, H, 0, 0x400u, 24, 0, 0xFFFFFF, 0, 0), out, 0u) == OK, "a 24-bit z-buffer");
    s_z = rd(out);
    CHECK(com(s_back, S_ADDATTACHED, 2, s_z) == OK && com(s_back, S_ADDATTACHED, 2, s_z) == 0x8876019Au, "attaches once");
    gp_write_u32(zcaps, 0x20000);
    CHECK(com(s_back, S_GETATTACHED, 3, zcaps, out) == OK && rd(out) == s_z && com(s_z, S_RELEASE, 1) == 2, "and is found by its caps");
    CHECK(com(s_d3d, D3_CREATEDEVICE, 5, iid_hal(), 0u, out, 0u) == INVALIDPARAMS && rd(out) == 0, "CreateDevice wants a surface");
    CHECK(com(s_d3d, D3_CREATEDEVICE, 5, iid_hal(), s_back, out, 0u) == OK, "CreateDevice");
    s_dev = rd(out);
    CHECK(com(s_d3d, D3_CREATEDEVICE, 5, iid_hal(), s_back, out, 0u) != OK && rd(out) == 0, "one device per surface");
    CHECK(com(s_dev, DV_GETRS, 3, (uint32_t)RS_ZENABLE, out) == OK && rd(out) == 1 && com(s_dev, DV_GETRS, 3, 23u, out) == OK && rd(out) == 4, "its default states");
    gp_write_u32(hal, 252), gp_write_u32(hel, 252);
    CHECK(com(s_dev, DV_GETCAPS, 3, hal, hel) == OK && rd(hal + 100 + 8) == 0x200B1u && rd(hal + 180) == 2048 && rd(hel + 4) == 0, "GetCaps writes both descriptions");
    gp_write_u32(hal, 200);
    CHECK(com(s_dev, DV_GETCAPS, 3, hal, hel) == INVALIDPARAMS && com(s_dev, DV_GETCAPS, 3, 0u, 0u) == INVALIDPARAMS, "only of the right size");
    g_fake_enum_count = 0;
    CHECK(com(s_dev, DV_ENUMTEX, 3, FAKE_ENUMCB, 0u) == OK && g_fake_enum_count == 3 && g_fake_enum_first_dword[2] == 16, "EnumTextureFormats: three 16-bit formats");
    CHECK(com(s_d3d, D3_CREATEVIEWPORT, 3, out, 0u) == OK, "CreateViewport");
    s_vp = rd(out);
    CHECK(clear_all(0) == VIEWPORTHASNODEVICE, "a viewport of no device cannot clear");
    CHECK(com(s_dev, DV_SETVIEWPORT, 2, s_vp) == INVALIDPARAMS && com(s_dev, DV_GETVIEWPORT, 2, out) == NOCURRENTVIEWPORT && rd(out) == 0, "nor be current");
    CHECK(com(s_dev, DV_ADDVIEWPORT, 2, 0u) == INVALIDPARAMS && com(s_dev, DV_ADDVIEWPORT, 2, s_vp) == OK && com(s_dev, DV_SETVIEWPORT, 2, s_vp) == OK, "AddViewport, SetCurrentViewport");
    gp_write_u32(vp_data, 44);
    CHECK(com(s_vp, VP_GET2, 2, vp_data) == VIEWPORTDATANOTSET, "no data yet");
    memset(d, 0, sizeof d);
    d[0] = 44, d[1] = 10, d[2] = 20, d[3] = 600, d[4] = 400, d[10] = f2u(1.0f);
    gp_copy_out(vp_data, d, sizeof d);
    CHECK(com(s_vp, VP_SET2, 2, vp_data) == OK && com(s_vp, VP_GET2, 2, vp_data) == OK && rd(vp_data + 12) == 600, "SetViewport2");
    gp_write_u32(vp_data, 40);
    CHECK(com(s_vp, VP_SET2, 2, vp_data) == INVALIDPARAMS, "of the right size");
    CHECK(com(s_dev, DV_GETTARGET, 2, out) == OK && com(rd(out), S_RELEASE, 1) > 0, "GetRenderTarget hands a counted reference");
    CHECK(com(s_dev, DV_SETTARGET, 3, s_back, 0u) == UNSUPPORTED && com(s_dev, 4, 2, out) == UNSUPPORTED, "what the game never calls is refused");
    CHECK(com(s_dev, DV_ADDREF, 1) == 2 && com(s_dev, DV_RELEASE, 1) == 1, "reference counts");
    CHECK(com(s_dev, DV_VALIDATE, 2, out) == OK && rd(out) == 1 && com(s_d3d, D3_EVICT, 1) == OK, "ValidateDevice, EvictManagedTextures");
    lx_d3d_stats(&st);
    CHECK(st.devices == 1 && st.viewports == 1, "one device, one viewport");
}

/* ---- C. scenes, states and draws ---- */

static uint32_t s_level_fog;
static int level_fog(uint32_t* color) {
    *color = s_level_fog;
    return 1;
}

static void test_scene_and_draws(void) {
    uint32_t out = scratch(16), at, ix = scratch(16);
    const uint16_t indices[6] = { 0, 1, 2, 0, 2, 3 }, bad[3] = { 0, 1, 4 };
    float m[16];
    lx_d3d_stats_t st;
    CHECK(draw() == SCENE_NOT_IN_SCENE && G.draws == 0, "no draw outside a scene");
    CHECK(com(s_dev, DV_END, 1) == SCENE_NOT_IN_SCENE && com(s_dev, DV_BEGIN, 1) == OK && com(s_dev, DV_BEGIN, 1) == SCENE_IN_SCENE, "BeginScene, EndScene");
    CHECK(draw() == OK && G.draws == 1 && G.prim == (int)FAN && G.count == 4 && G.index_count == 0, "DrawPrimitive");
    CHECK(G.v[0].sx == 20.0f && G.v[0].sy == 40.0f && G.v[0].sz == 0.5f && G.v[0].rhw == 0.5f && G.v[0].diffuse == 0x80FF0000u && G.v[0].specular == 0x40112233u &&
              G.v[0].tu == 0.25f && G.v[0].tv == 0.75f,
          "vertices at the target's scale, colours and the fog factor (specular alpha) untouched");
    CHECK(G.scissor[0] == 1 && G.scissor[1] == 20 && G.scissor[2] == 40 && G.scissor[3] == 1200 && G.scissor[4] == 800, "the viewport is the scissor");
    {
        const uint32_t vp_at = scratch(44), draws = (uint32_t)G.draws;
        const uint32_t other[11] = { 44, 30, 50, 300, 200, 0, 0, 0, 0, 0, f2u(1.0f) }, first[11] = { 44, 10, 20, 600, 400, 0, 0, 0, 0, 0, f2u(1.0f) };
        gp_copy_out(vp_at, other, sizeof other);
        CHECK(com(s_vp, VP_SET2, 2, vp_at) == OK && draw() == OK && G.scissor[1] == 60 && G.scissor[2] == 100 && G.scissor[3] == 600 && G.scissor[4] == 400,
              "a changed viewport is the new scissor, not the box kept from the draw before");
        gp_copy_out(vp_at, first, sizeof first);
        CHECK(com(s_vp, VP_SET2, 2, vp_at) == OK && draw() == OK && G.scissor[1] == 20 && G.scissor[2] == 40 && G.scissor[3] == 1200 && G.scissor[4] == 800,
              "and the first viewport is back after it");
        G.draws = draws;
    }
    gp_copy_out(ix, indices, sizeof indices);
    at = vertices(0, 0, 0, 0, 0);
    CHECK(com(s_dev, DV_DRAWINDEXED, 8, 4u, FVF_TLVERTEX, at, 4u, ix, 6u, 0x1Cu) == OK && G.draws == 2 && G.index_count == 6, "DrawIndexedPrimitive");
    gp_copy_out(ix, bad, sizeof bad);
    CHECK(com(s_dev, DV_DRAWINDEXED, 8, 4u, FVF_TLVERTEX, at, 4u, ix, 3u, 0x1Cu) == INVALIDPARAMS && G.draws == 2, "an index past the vertices is refused");
    CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, 0x10u, 4u, 0u) == INVALIDPARAMS && com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, 0u, 4u, 0u) == INVALIDPARAMS, "and so is memory that is not there");
    CHECK(com(s_dev, DV_DRAW, 6, FAN, 0x112u, at, 4u, 0u) == INVALIDPARAMS && com(s_dev, DV_DRAW, 6, 9u, FVF_TLVERTEX, at, 4u, 0u) == INVALIDPARAMS, "untransformed vertices and unknown primitives too");
    CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 2u, 0u) == OK && G.draws == 2, "two vertices draw nothing");
    {
        const uint32_t no_specular = scratch(4 * 28);
        for (uint32_t i = 0; i < 4; i++) {
            const uint32_t v[7] = { f2u(5.0f + (float)i), f2u(7.0f), f2u(0.25f), f2u(0.5f), 0x11223344u, f2u(0.125f), f2u(0.625f) };
            gp_copy_out(no_specular + i * 28, v, sizeof v);
        }
        CHECK(com(s_dev, DV_DRAW, 6, FAN, 0x144u, no_specular, 4u, 0u) == OK && G.draws == 3 && G.v[3].sx == 16.0f && G.v[3].sy == 14.0f &&
                  G.v[3].sz == 0.25f && G.v[3].rhw == 0.5f && G.v[3].diffuse == 0x11223344u && G.v[3].specular == 0xFF000000u &&
                  G.v[3].tu == 0.125f && G.v[3].tv == 0.625f,
              "a layout without specular keeps the default fog factor at the target's scale");
        lx_d3d_set_gpu(&k_guest_ops);
        at = vertices(10, 20, 0.5f, 0x80FF0000u, 0x40112233u);
        CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu) == OK && G.draws == 3 && G.guest_draws == 1 &&
                  G.guest_fvf == FVF_TLVERTEX && G.guest_vertices == gm_ptr_checked(at, 4 * 32, 0) && G.count == 4 && G.prim == (int)FAN,
              "a renderer that reads the guest's vertices gets them in place, with their layout");
        CHECK(G.scissor[0] == 1 && G.scissor[1] == 20 && G.scissor[2] == 40 && G.scissor[3] == 1200 && G.scissor[4] == 800,
              "and the same viewport");
        gp_copy_out(ix, indices, sizeof indices);
        CHECK(com(s_dev, DV_DRAWINDEXED, 8, 4u, FVF_TLVERTEX, at, 4u, ix, 6u, 0x1Cu) == OK && G.guest_draws == 2 && G.index_count == 6,
              "indexed too");
        lx_d3d_stats(&st);
        CHECK(st.guest_vertex_draws == 2, "and they are counted (%llu)", st.guest_vertex_draws);
        lx_d3d_set_gpu(&k_tl_ops);
        CHECK(com(s_dev, DV_DRAWINDEXED, 8, 4u, FVF_TLVERTEX, at, 4u, ix, 6u, 0x1Cu) == OK && G.tl_draws == 1 && G.draws == 3 &&
                  G.guest_vertices == gm_ptr_checked(at, 4 * 32, 0) && G.count == 4 && G.index_count == 6 && G.tl_scale[0] == 2.0f &&
                  G.tl_scale[1] == 2.0f,
              "a renderer that scales D3DTLVERTEX as it copies them gets the guest's in place with the target's scale");
        CHECK(com(s_dev, DV_DRAW, 6, FAN, 0x144u, no_specular, 4u, 0u) == OK && G.tl_draws == 1 && G.draws == 4 && G.v[3].sx == 16.0f &&
                  G.v[3].specular == 0xFF000000u,
              "other layouts are still converted for it");
        {
            const uint32_t odd = scratch(4 * 32 + 16) + 2u;
            gp_copy_out(odd, gm_ptr_checked(at, 4 * 32, 0), 4 * 32);
            CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, odd, 4u, 0u) == OK && G.tl_draws == 1 && G.draws == 5 && G.v[0].sx == 20.0f,
                  "and so are vertices that are not aligned");
        }
        lx_d3d_stats(&st);
        CHECK(st.guest_vertex_draws == 3, "the in-place draws are counted (%llu)", st.guest_vertex_draws);
        lx_d3d_set_gpu(&k_ops);
    }

    CHECK(com(s_dev, DV_SETRS, 3, 200u, 1u) == INVALIDPARAMS && com(s_dev, DV_SETRS, 3, 0x1000u, 1u) == INVALIDPARAMS, "unknown states are refused");
    CHECK(com(s_dev, DV_SETRS, 3, (uint32_t)RS_FOGTABLEMODE, 3u) == INVALIDPARAMS && com(s_dev, DV_SETRS, 3, (uint32_t)RS_ZBIAS, 17u) == INVALIDPARAMS &&
              com(s_dev, DV_SETRS, 3, (uint32_t)RS_SRCBLEND, 0u) == INVALIDPARAMS,
          "and values Direct3D 6 does not have");
    lx_d3d_stats(&st);
    CHECK(st.refused_states == 5, "refused states are counted (%llu)", st.refused_states);

    state(RS_FOGENABLE, 1), state(RS_FOGCOLOR, 0xFF203040u), state(RS_SPECULAR, 1), state(RS_ZWRITE, 0);
    draw();
    CHECK(G.state.fog_enable == 1 && G.state.fog_color == 0xFF203040u && G.state.specular_enable == 1 && G.state.z_write == 0, "fog, its colour, specular and depth reach the draw");
    state(RS_FOGENABLE, 0), state(RS_FOGCOLOR, 0xFF010203u);
    draw();
    CHECK(G.state.fog_enable == 0 && G.state.fog_color == 0xFF010203u, "and change in the middle of a scene");
    state(RS_FOGENABLE, 1), state(RS_SPECULAR, 0), state(RS_ZWRITE, 1);
    CHECK(com(s_dev, DV_END, 1) == OK, "EndScene");
    lx_d3d_set_fog_sync(level_fog);
    s_level_fog = 0x00A0B0C0u;
    com(s_dev, DV_BEGIN, 1);
    draw();
    CHECK(G.state.fog_color == 0xFFA0B0C0u, "a scene starts with the level's fog colour (0x%08X)", G.state.fog_color);
    com(s_dev, DV_END, 1);
    s_level_fog = 0x00112233u;
    com(s_dev, DV_BEGIN, 1);
    draw();
    CHECK(G.state.fog_color == 0xFF112233u, "which follows a level change");
    lx_d3d_set_fog_sync(NULL);

    CHECK(com(s_dev, DV_SETTSS, 4, 0u, 12u, 3u) == OK, "stage 0 ADDRESS clamp");
    draw();
    CHECK(G.state.tex_addr_u == 3 && G.state.tex_addr_v == 3, "sets both axes");
    CHECK(com(s_dev, DV_SETTSS, 4, 0u, 12u, 4u) == INVALIDPARAMS && com(s_dev, DV_SETTSS, 4, 9u, 12u, 1u) == INVALIDPARAMS && com(s_dev, DV_SETTSS, 4, 0u, 1u, 1u) == INVALIDPARAMS, "invalid stage states are refused");
    CHECK(com(s_dev, DV_GETTSS, 4, 0u, 13u, out) == OK && rd(out) == 3, "GetTextureStageState");
    CHECK(com(s_dev, DV_SETTSS, 4, 0u, 12u, 1u) == OK && com(s_dev, DV_SETTSS, 4, 0u, 16u, 2u) == OK && com(s_dev, DV_SETTSS, 4, 0u, 17u, 2u) == OK, "wrap, linear");
    for (int i = 0; i < 16; i++) m[i] = (float)i;
    at = scratch(64);
    gp_copy_out(at, m, sizeof m);
    CHECK(com(s_dev, DV_SETTRANSFORM, 3, 1u, at) == OK && com(s_dev, DV_GETTRANSFORM, 3, 1u, at + 0) == OK && com(s_dev, DV_SETTRANSFORM, 3, 9u, at) == INVALIDPARAMS, "transforms are stored");
    G.open_ok = 0;
    CHECK((int32_t)draw() < 0 && (int32_t)clear_all(0) < 0, "no GPU frame: draws and clears fail instead of pretending");
    G.open_ok = 1;
}

/* ---- D. textures ---- */

static void frame(void) {
    com(s_dev, DV_END, 1);
    com(s_front, S_FLIP, 3, 0u, 1u);
    com(s_dev, DV_BEGIN, 1);
}

static void test_textures(void) {
    uint32_t sys = texture(TEXTURE_SYSTEM, 64, 32), vid = texture(TEXTURE_VIDEO, 64, 32), other = texture(TEXTURE_VIDEO, 32, 32), out = scratch(16), key = scratch(8);
    uint32_t sys_t = texture_face(sys), vid_t = texture_face(vid), other_t = texture_face(other), creates, updates;
    lx_d3d_stats_t st;
    fm_summary_t fs;
    CHECK(sys_t && vid_t && com(s_back, S_QI, 3, iid_tex2(), out) == E_NOINTERFACE, "IDirect3DTexture2 is a face of texture surfaces only");
    CHECK(com(vid_t, 0, 3, iid_surface4(), out) == OK && rd(out) == vid && com(vid, S_RELEASE, 1) == 2, "and shares their references");
    CHECK(com(s_dev, DV_SETTEXTURE, 3, 0u, vid) == INVALIDPARAMS && com(s_dev, DV_SETTEXTURE, 3, 8u, vid_t) == INVALIDPARAMS, "SetTexture wants a texture and a stage");
    CHECK(com(s_dev, DV_SETTEXTURE, 3, 0u, vid_t) == OK && com(s_dev, DV_GETTEXTURE, 3, 0u, out) == OK && rd(out) == vid_t && com(vid_t, TX_RELEASE, 1) == 3, "the device holds a reference");
    CHECK(com(vid_t, TX_LOAD, 2, other_t) == INVALIDPARAMS && com(vid_t, TX_LOAD, 2, 0u) == INVALIDPARAMS && com(vid_t, TX_LOAD, 2, vid_t) == OK, "Load wants a texture of the same shape");
    write_texel(sys, 0, 0, 0xF00F);
    CHECK(com(vid_t, TX_LOAD, 2, sys_t) == OK, "Load");
    creates = G.creates;
    fm_reset();
    fm_frame_presented(1000.0, 0);
    draw();
    CHECK(G.creates == creates + 1 && G.desc_w == 64 && G.desc_levels == 7 && G.texel0[G.creates] == 0xFF0000FFu && G.state.has_texture && G.state.texture_id == G.creates,
          "the first draw uploads the texture with its mip levels (%u levels, 0x%08X)", G.desc_levels, G.texel0[G.creates]);
    updates = G.updates;
    draw();
    fm_frame_presented(1010.0, 0);
    fm_summary(FM_SCOPE_SESSION, &fs);
    CHECK(fs.per_frame[FM_TEXTURE_MISSES] == 1.0 && fs.per_frame[FM_TEXTURE_HITS] >= 1.0,
          "the texture cache counts the guest's surface: one miss, then hits (%.0f, %.0f)", fs.per_frame[FM_TEXTURE_MISSES],
          fs.per_frame[FM_TEXTURE_HITS]);
    CHECK(com(vid_t, TX_LOAD, 2, sys_t) == OK, "the same pixels again");
    draw();
    CHECK(G.updates == updates, "an unchanged Load uploads nothing");
    for (int i = 0; i < 4; i++) {
        frame();
        write_texel(sys, 5, 3, (uint16_t)(0xF100 + i));
        com(vid_t, TX_LOAD, 2, sys_t);
        draw();
    }
    lx_d3d_stats(&st);
    CHECK(st.dynamic_textures == 1 && G.desc_levels <= 1, "a texture loaded every frame (water, terrain shadows) keeps level 0 only");
    frame();
    updates = G.updates;
    G.partials = 0;
    write_texel(sys, 5, 3, 0xF222);
    com(vid_t, TX_LOAD, 2, sys_t);
    draw();
    CHECK(G.partials == 1 && G.updates == updates + 1 && G.dirty.y == 3 && G.dirty.h == 1 && G.dirty.x <= 5 && G.dirty.x + (int32_t)G.dirty.w >= 6,
          "and only the rows that changed are uploaded (%d,%d %ux%u)", G.dirty.x, G.dirty.y, G.dirty.w, G.dirty.h);
    gp_write_u32(key, 0xF222), gp_write_u32(key + 4, 0xF222);
    updates = G.updates;
    CHECK(com(sys, S_SETCOLORKEY, 3, 8u, key) == OK && com(vid_t, TX_LOAD, 2, sys_t) == OK, "a colour key travels with Load");
    draw();
    CHECK(G.updates == updates + 1, "and uploads the texture again");
    write_texel(vid, 1, 1, 0xF333);
    updates = G.updates;
    draw();
    CHECK(G.updates == updates + 1, "a Lock of the drawn texture too");
    G.generation++;
    memset(G.alive, 0, sizeof G.alive);
    creates = G.creates;
    draw();
    CHECK(G.creates == creates + 1, "a renderer created again gets every texture again");
    CHECK(com(s_dev, DV_SETTEXTURE, 3, 0u, 0u) == OK, "SetTexture(NULL)");
    draw();
    CHECK(!G.state.has_texture, "draws untextured");
    G.destroys = 0;
    com(vid_t, TX_RELEASE, 1);
    CHECK(com(vid, S_RELEASE, 1) == 0 && G.destroys == 1, "the last reference destroys the GPU texture");
    com(sys_t, TX_RELEASE, 1), com(sys, S_RELEASE, 1), com(other_t, TX_RELEASE, 1), com(other, S_RELEASE, 1);
}

/* A custom level's picture in place of a texture. */
static void test_override(void) {
    static const char* const k_files[] = { "data/texhw/Map/w/crate.bmp", "data/texhw/Map/w/crate.norm.bmp" };
    const jpt_lit_vertex_t lit[4] = { { { 0, 0, 1, 1 }, { 1, 0, 0, 0 }, { 1, 0 } } };
    jpt_lit_draw_t lit_draw = { 0, 4, 0, 0xFFFFFF, lit };
    static uint8_t file[4096];
    const uint32_t vid = texture(TEXTURE_VIDEO, 64, 32), sys = texture(TEXTURE_SYSTEM, 64, 32), vid_t = texture_face(vid), sys_t = texture_face(sys);
    uint32_t creates;
    char dir[600], base[500];
    size_t size = fx_bmp(file, 8, 8, 24, 0x00AABBCCu);
    snprintf(base, sizeof base, "%s/jpt_texhw_linux", getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    snprintf(dir, sizeof dir, "%s/custom_levels/Tex", base);
    CHECK(fx_file(dir, "texhw/Map/w/crate.bmp", file, size), "a picture");
    size = fx_bmp(file, 4, 4, 24, 0x008080FFu);
    CHECK(fx_file(dir, "texhw/Map/w/crate.norm.bmp", file, size) && fx_activate(base, k_files, 2), "the package");
    jpt_texhw_name(1, "Map\\w\\crate.bmp");
    jpt_texhw_frame();
    CHECK(com(s_dev, DV_SETTEXTURE, 3, 0u, vid_t) == OK && com(vid_t, TX_LOAD, 2, sys_t) == OK, "a texture");
    creates = G.creates;
    lx_d3d_texture_override(vid_t, jpt_texhw_find(1));
    draw();
    CHECK(G.creates == creates + 1 && G.desc_w == 8 && G.texel0[G.creates] == 0xFFAABBCCu && G.state.texture_id == G.creates, "the picture is drawn in its place (0x%08X)", G.texel0[G.creates]);
    draw();
    CHECK(G.creates == creates + 1 && !G.state.lit, "and uploaded once");
    lit_draw.normal = jpt_texhw_normal(1);
    jpt_lit_set_draw(&lit_draw);
    draw();
    CHECK(G.creates == creates + 2 && G.desc_w == 4 && G.state.lit == &lit_draw && G.state.normal_id == G.creates && G.state.texture_id == creates + 1, "a normal map lights it");
    jpt_lit_set_draw(NULL);
    draw();
    CHECK(G.creates == creates + 2 && !G.state.lit, "only the polygon it is for");
    creates++;
    write_texel(sys, 0, 0, 0xF00F);
    com(vid_t, TX_LOAD, 2, sys_t);
    draw();
    CHECK(G.creates == creates + 2 && G.desc_w == 64, "another texture in the surface is its own again");
    lx_d3d_texture_override(vid_t, jpt_texhw_find(1));
    jpt_custom_level_deactivate();
    draw();
    CHECK(G.creates == creates + 2 && G.desc_w == 64, "and so it is after the session");
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(vid_t, TX_RELEASE, 1), com(vid, S_RELEASE, 1), com(sys_t, TX_RELEASE, 1), com(sys, S_RELEASE, 1);
    CHECK(temp_tree_remove(base), "the package folder is removed");
}

static void test_many_textures(void) {
    static uint32_t many[1200];
    unsigned before = lx_ddraw_surface_count(), made = 0;
    for (int i = 0; i < 1200; i++) many[i] = texture(TEXTURE_VIDEO, 8, 8), made += many[i] != 0;
    CHECK(made == 1200 && lx_ddraw_surface_count() == before + 1200, "a level's worth of textures (%u)", made);
    for (int i = 0; i < 1200; i++) com(many[i], S_RELEASE, 1);
    CHECK(lx_ddraw_surface_count() == before, "all released");
}

static void test_early_cutout(void) {
    uint32_t z, z_write, alpha_test, alpha_blend;
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    draw();
    z = G.state.z_enable, z_write = G.state.z_write, alpha_test = G.state.alpha_test, alpha_blend = G.state.alpha_blend;
    state(RS_ZENABLE, 1), state(RS_ZWRITE, 1), state(RS_ALPHATEST, 1);
    blend(1);
    lx_d3d_early_cutout(1);
    draw();
    CHECK(G.state.alpha_test && !G.state.alpha_blend, "before the depth sort a depth-writing alpha-tested draw does not blend");
    state(RS_ZWRITE, 0);
    draw();
    CHECK(G.state.alpha_blend, "one that writes no depth still blends");
    state(RS_ZWRITE, 1), state(RS_ALPHATEST, 0);
    draw();
    CHECK(G.state.alpha_blend, "and so does one without the alpha test");
    state(RS_ALPHATEST, 1);
    lx_d3d_early_cutout(0);
    draw();
    CHECK(G.state.alpha_blend, "the depth sort's draws blend again");
    state(RS_ZENABLE, z), state(RS_ZWRITE, z_write), state(RS_ALPHATEST, alpha_test);
    blend((int)alpha_blend);
}

/* ---- E. water and sky ---- */

static void water_texture(uint32_t surface, float a) {
    uint32_t pitch, va = lock(surface, &pitch);
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) fx_water_store((uintptr_t)gm_ptr_checked(va + y * pitch + x * 2, 2, 1), a, -a);
    *pixels(va, 2) = (uint16_t)(0x8000u | (unsigned)(a * 100.0f));
    com(surface, S_UNLOCK, 2, 0u);
}

static void test_water(void) {
    uint32_t sys_a = texture(TEXTURE_SYSTEM, 16, 16), vid_a = texture(TEXTURE_VIDEO, 16, 16), sys_b = texture(TEXTURE_SYSTEM, 16, 16), vid_b = texture(TEXTURE_VIDEO, 16, 16);
    uint32_t sys_c = texture(TEXTURE_SYSTEM, 16, 16), vid_c = texture(TEXTURE_VIDEO, 16, 16);
    uint32_t sa = texture_face(sys_a), va = texture_face(vid_a), sb = texture_face(sys_b), vb = texture_face(vid_b), sc = texture_face(sys_c), vc = texture_face(vid_c);
    uint32_t slot_a;
    lx_d3d_configure_effects(1, 1, 2);
    blend(1);
    water_texture(sys_a, 0.25f), water_texture(sys_b, 0.5f);
    write_texel(sys_c, 0, 0, 0x8123);
    com(va, TX_LOAD, 2, sa), com(vb, TX_LOAD, 2, sb), com(vc, TX_LOAD, 2, sc);
    G.waves = 0;
    com(s_dev, DV_SETTEXTURE, 3, 0u, va);
    draw();
    slot_a = G.wave_slot;
    CHECK(G.state.water_mode == 1 && G.waves == 1 && G.wave_w == 16 && G.wave0 == 0.25f, "a blended draw of a texture the water rows wrote is refracted, with its waves (%g)", (double)G.wave0);
    CHECK(G.bounds[0] > 0.0f && G.bounds[2] < 1.0f, "sampling stays inside the game's view");
    draw();
    CHECK(G.state.water_mode == 1 && G.waves == 1 && !G.has_waves, "waves that did not change are not uploaded again");
    com(s_dev, DV_SETTEXTURE, 3, 0u, vb);
    draw();
    CHECK(G.state.water_mode == 1 && G.wave_slot != slot_a && G.wave0 == 0.5f, "another water keeps its own wave field");
    com(s_dev, DV_SETTEXTURE, 3, 0u, va);
    G.waves = 0;
    draw();
    CHECK(G.wave_slot == slot_a && G.waves == 0, "and the first one's is still there");
    water_texture(sys_a, 0.75f);
    com(va, TX_LOAD, 2, sa);
    draw();
    CHECK(G.waves == 1 && G.wave0 == 0.75f, "new rows reach their own field");
    com(s_dev, DV_SETTEXTURE, 3, 0u, vc);
    draw();
    CHECK(G.state.water_mode == 0 && G.state.alpha_blend, "another transparent texture is not water");
    com(s_dev, DV_SETTEXTURE, 3, 0u, va);
    blend(0);
    draw();
    CHECK(G.state.water_mode == 0, "nor an opaque draw");
    blend(1);
    lx_d3d_configure_effects(0, 1, 2);
    draw();
    CHECK(G.state.water_mode == 0 && G.state.has_texture, "Water refraction Off draws the retail water");
    lx_d3d_configure_effects(1, 1, 2);
    draw();
    CHECK(G.state.water_mode == 1, "and On refracts it again");
    com(va, TX_LOAD, 2, sc);
    draw();
    CHECK(G.state.water_mode == 0, "a texture loaded from elsewhere stops being water");
    com(va, TX_LOAD, 2, sa);
    draw();
    CHECK(G.state.water_mode == 1, "until the rows' source is loaded again");
    com(sa, TX_RELEASE, 1), com(sys_a, S_RELEASE, 1);
    draw();
    CHECK(G.state.water_mode == 0, "a freed source is no wave field");
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    blend(0);
    com(va, TX_RELEASE, 1), com(vid_a, S_RELEASE, 1), com(sb, TX_RELEASE, 1), com(sys_b, S_RELEASE, 1), com(vb, TX_RELEASE, 1), com(vid_b, S_RELEASE, 1);
    com(sc, TX_RELEASE, 1), com(sys_c, S_RELEASE, 1), com(vc, TX_RELEASE, 1), com(vid_c, S_RELEASE, 1);
}

static void test_sky(void) {
    const float sky[5] = { 1.5f, 0.25f, 0.5f, 0.1f, 0.9f };
    float bad[5];
    memcpy(bad, sky, sizeof bad);
    bad[3] = 50.0f;
    draw();
    CHECK(G.state.sky_mode == 0, "no sky outside the sky's draws");
    lx_d3d_sky_begin(sky);
    draw();
    CHECK(G.state.sky_mode == 1 && G.state.water_mode == 0 && !memcmp(G.sky_params, sky, sizeof sky), "the sky's draws take the enhanced sky and its parameters");
    lx_d3d_sky_end();
    draw();
    CHECK(G.state.sky_mode == 0, "and nothing after them");
    lx_d3d_sky_begin(bad);
    draw();
    CHECK(G.state.sky_mode == 0, "bounds it cannot use draw the retail sky");
    lx_d3d_sky_end();
    lx_d3d_configure_effects(1, 0, 2);
    lx_d3d_sky_begin(sky);
    draw();
    CHECK(G.state.sky_mode == 0, "Enhanced sky Off draws the retail sky");
    lx_d3d_sky_end();
    lx_d3d_configure_effects(1, 1, 2);
}

/* ---- F. the picture the CPU and the GPU share ---- */

static int s_shown = 1;
static int scene_shown(void) { return s_shown; }
static int s_text_on;
static int text_drawing(void) { return s_text_on; }

/* GetDC over the GPU's picture: the game's text overlay only writes, so it needs no readback; any other DC reads. */
static void test_text_dc(void) {
    uint32_t pitch = 0, out = scratch(4), va;
    test_profile_activate(); /* the text overlay's caller is a guest address of the profile */
    draw();
    va = lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    draw();
    G.reads = 0;
    CHECK(com(s_back, S_GETDC, 2, out) == OK && G.reads == 1, "a GetDC after a draw reads the scene back (%u)", G.reads);
    com(s_back, S_RELEASEDC, 2, rd(out));
    draw();
    lx_d3d_set_text_drawing(text_drawing);
    s_text_on = 1;
    G.reads = G.overlays = 0;
    CHECK(com(s_back, S_GETDC, 2, out) == OK && G.reads == 0, "the game's text overlay gets its DC without a readback (%u)", G.reads);
    CHECK(*pixels(va + 10 * pitch + 2 * 10, 2) != TSYNC_UNWRITTEN, "and nothing of its CPU copy is captured before GDI draws");
    {
        const int32_t box[4] = { 290, 30, 320, 50 };
        lx_d3d_text_box((const uint8_t*)pixels(va, 2), box);
    }
    CHECK(*pixels(va + 35 * pitch + 2 * 295, 2) == TSYNC_UNWRITTEN && *pixels(va + 10 * pitch + 2 * 10, 2) != TSYNC_UNWRITTEN,
          "a string's box captures its tiles only");
    *pixels(va + 40 * pitch + 2 * 300, 2) = 0xFFFF;
    com(s_back, S_RELEASEDC, 2, rd(out));
    s_text_on = 0;
    draw();
    CHECK(G.reads == 0 && G.overlays == 1 && G.overlay.x <= 300 && G.overlay.x + (int32_t)G.overlay.w > 300 && G.overlay.y <= 40 &&
              G.overlay.w <= 3 && G.overlay.h <= 3,
          "and the next draw composites only the text's pixels (%d,%d %ux%u)", G.overlay.x, G.overlay.y, G.overlay.w, G.overlay.h);
    {
        /* The tile above the string was captured, nothing was drawn in it and the composite found it unchanged. */
        const int32_t above[4] = { 290, 5, 300, 20 };
        fm_summary_t fs;
        fm_reset();
        fm_frame_presented(1000.0, 0);
        s_text_on = 1;
        com(s_back, S_GETDC, 2, out);
        lx_d3d_text_box((const uint8_t*)pixels(va, 2), above);
        com(s_back, S_RELEASEDC, 2, rd(out));
        s_text_on = 0;
        fm_frame_presented(1010.0, 0);
        fm_summary(FM_SCOPE_SESSION, &fs);
        CHECK(fs.per_frame[FM_TARGET_FILLED_PIXELS] == 0.0 && fs.per_frame[FM_TARGET_FILL_SKIPPED_PIXELS] == 32.0 * 32.0 &&
                  *pixels(va + 10 * pitch + 2 * 295, 2) == TSYNC_UNWRITTEN,
              "a second capture of a tile left unwritten sets nothing (%.0f set, %.0f skipped)", fs.per_frame[FM_TARGET_FILLED_PIXELS],
              fs.per_frame[FM_TARGET_FILL_SKIPPED_PIXELS]);
        draw();
    }
    lx_d3d_set_text_drawing(NULL);
    jpt_profile_reset();
}

static uint32_t s_locker;
static uint32_t locker(void) { return s_locker; }

/* BeginFrame Locks the screen each frame only for its address: nothing is captured or compared for it, and a Lock that
 * does write afterwards still reaches the picture. */
static void test_begin_frame_lock(void) {
    uint32_t pitch = 0, va;
    fm_summary_t fs;
    test_profile_activate();
    draw();
    lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    draw();
    lx_d3d_set_lock_caller(locker);
    fm_reset();
    fm_frame_presented(1000.0, 0);
    G.reads = G.overlays = 0;
    s_locker = LOCK_CALLER_BEGIN_FRAME;
    va = lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    draw();
    fm_frame_presented(1010.0, 0);
    fm_summary(FM_SCOPE_SESSION, &fs);
    CHECK(va && !G.reads && !G.overlays && fs.per_frame[FM_TARGET_FILLED_PIXELS] == 0.0 && fs.per_frame[FM_TARGET_FILL_SKIPPED_PIXELS] == 0.0 &&
              fs.per_frame[FM_TARGET_SCANNED_PIXELS] == 0.0,
          "BeginFrame's Lock costs no capture and no compare (%u reads, %u overlays, %.0f set, %.0f compared)", G.reads, G.overlays,
          fs.per_frame[FM_TARGET_FILLED_PIXELS], fs.per_frame[FM_TARGET_SCANNED_PIXELS]);
    s_locker = LOCK_CALLER_FILL_RECT;
    va = lock(s_back, &pitch);
    CHECK(va && !G.reads && *pixels(va + 10 * pitch + 2 * 10, 2) == TSYNC_UNWRITTEN, "a Lock that writes after it captures the picture");
    *pixels(va + 40 * pitch + 2 * 300, 2) = 0xFFFF;
    com(s_back, S_UNLOCK, 2, 0u);
    draw();
    CHECK(!G.reads && G.overlays == 1 && G.overlay.x <= 300 && G.overlay.x + (int32_t)G.overlay.w > 300 && G.overlay.y <= 40 &&
              G.overlay.y + (int32_t)G.overlay.h > 40,
          "and its pixel is composited (%d,%d %ux%u)", G.overlay.x, G.overlay.y, G.overlay.w, G.overlay.h);
    lx_d3d_set_lock_caller(NULL);
    jpt_profile_reset();
}

static void text_frame(uint32_t font, const char* text) {
    const uint32_t out = scratch(4), string = put_string(scratch(32), text);
    uint32_t pitch = 0, dc, old;
    draw();
    lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    s_text_on = 1;
    com(s_back, S_GETDC, 2, out);
    dc = rd(out);
    old = G32(SelectObject, 2, dc, font);
    G32(SetBkMode, 2, dc, 1u);
    G32(SetTextColor, 2, dc, 0x0000FFu);
    G32(TextOutA, 5, dc, 100u, 100u, string, (uint32_t)strlen(text));
    G32(SelectObject, 2, dc, old);
    com(s_back, S_RELEASEDC, 2, dc);
    s_text_on = 0;
    tl_frame_end();
    G.reads = G.overlays = 0;
    draw();
}

/* The text layer's claim puts back the pixels it found: an earlier frame's line must not come back with them. */
static void test_text_after_text(void) {
    const uint32_t font = G32(CreateFontA, 14, 0xFFFFFFF0u, 0u, 0u, 0u, 400u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, put_string(scratch(16), "Arial"));
    const uint32_t aliased = lx_gdi_font_aliased(font);
    test_profile_activate();
    lx_d3d_set_lock_caller(locker);
    lx_d3d_set_text_drawing(text_drawing);
    lx_gdi_set_text_layer(text_drawing);
    lx_gdi_set_draw_sink(lx_d3d_text_box);
    s_locker = LOCK_CALLER_BEGIN_FRAME;
    text_frame(aliased, "WWWWWW");
    CHECK(!G.reads && G.overlays == 1 && G.overlay.w > 40, "the first line is composited (%u reads, %u overlays, %u wide)", G.reads, G.overlays, G.overlay.w);
    text_frame(aliased, "i");
    CHECK(!G.reads && G.overlays == 1 && G.overlay.w > 0 && G.overlay.w < 12 && G.overlay.h < 24,
          "the next frame's line is composited alone, without the box or the text left in the copy (%u overlays, %ux%u)", G.overlays,
          G.overlay.w, G.overlay.h);
    lx_gdi_set_draw_sink(NULL);
    lx_gdi_set_text_layer(NULL);
    lx_d3d_set_text_drawing(NULL);
    lx_d3d_set_lock_caller(NULL);
    s_locker = 0;
    G32(DeleteObject, 1, aliased);
    G32(DeleteObject, 1, font);
    jpt_profile_reset();
}

#define MW 100u
#define MH 70u

static void fill_pattern(uint16_t* copy, uint16_t* reference) {
    for (unsigned i = 0; i < MW * MH; i++) copy[i] = (uint16_t)(i * 7u + 1u), reference[i] = (uint16_t)(i * 13u + 2u);
}

static void count_rects(void* context, const d3dt_rect_t* r) {
    (void)context;
    (void)r;
}

static int all_unwritten(const uint16_t* p, const d3dt_rect_t* r) {
    for (long y = r->top; y < r->bottom; y++)
        for (long x = r->left; x < r->right; x++)
            if (p[(size_t)y * MW + (size_t)x] != TSYNC_UNWRITTEN) return 0;
    return 1;
}

/* Capture fills skip the tiles that already hold the mark in a pixel array; a write forgets them; a composite that found
 * the copy equal to the reference lends one array's marks to the other (target_sync.c). */
/* linux_d3d_target.c compares a large region in row bands on the resource workers: the bands' boxes bound exactly what the
 * whole region's box does, wherever the band edges fall in the tiles. */
static void test_banded_compare(void) {
    enum { BW = 1024, BH = 600 };
    static uint16_t copy[BW * BH], reference[BW * BH];
    static tsync_marks_t copy_marks, reference_marks;
    static const long spots[][2] = { { 5, 3 }, { 700, 299 }, { 1023, 599 }, { 300, 300 }, { 64, 450 } };
    const d3dt_rect_t all = { 0, 0, BW, BH };
    d3dt_rect_t whole, band, merged;
    uint64_t written[2];
    int whole_changed, bad = 0;
    tsync_marks_reset(&copy_marks, BW, BH);
    tsync_marks_reset(&reference_marks, BW, BH);
    tsync_capture_fill((uint8_t*)copy, BW * 2, reference, BW, &all, &copy_marks, &reference_marks, written);
    for (size_t i = 0; i < sizeof spots / sizeof spots[0]; i++) copy[spots[i][1] * BW + spots[i][0]] = 0x1234;
    {
        const d3dt_rect_t tile = { 320, 96, 352, 128 };
        tsync_marks_forget(&reference_marks, &tile);
        reference[100 * BW + 330] = 0x0F0F;
    }
    whole_changed = tsync_changed_box_marked((const uint8_t*)copy, BW * 2, reference, BW, &all, NULL, &reference_marks, &whole);
    CHECK(whole_changed && whole.left == 5 && whole.top == 3 && whole.right == 1024 && whole.bottom == 600,
          "the whole region's box holds every change (%ld,%ld..%ld,%ld)", whole.left, whole.top, whole.right, whole.bottom);
    for (long n = 2; n <= 5; n++) {
        const long rows = (BH + n - 1) / n;
        int any = 0;
        memset(&merged, 0, sizeof merged);
        for (long i = 0; i < n; i++) {
            d3dt_rect_t r = all, b;
            r.top = i * rows;
            r.bottom = r.top + rows < BH ? r.top + rows : BH;
            if (r.bottom <= r.top || !tsync_changed_box_marked((const uint8_t*)copy, BW * 2, reference, BW, &r, NULL, &reference_marks, &b))
                continue;
            if (!any) merged = b;
            if (b.left < merged.left) merged.left = b.left;
            if (b.top < merged.top) merged.top = b.top;
            if (b.right > merged.right) merged.right = b.right;
            if (b.bottom > merged.bottom) merged.bottom = b.bottom;
            any = 1;
        }
        bad += !any || memcmp(&merged, &whole, sizeof whole) != 0;
    }
    CHECK(bad == 0, "two to five bands, tile-aligned or not, give the whole region's box (%d differ)", bad);
    band = all;
    band.top = 301;
    band.bottom = 449;
    CHECK(!tsync_changed_box_marked((const uint8_t*)copy, BW * 2, reference, BW, &band, NULL, &reference_marks, &merged),
          "a band between the changes finds none");
}

typedef struct {
    uint16_t* copy;
    uint16_t* reference;
    tsync_marks_t* copy_marks;
    tsync_marks_t* reference_marks;
    d3dt_rect_t region;
    uint64_t written[2];
} test_fill_band_t;

static void test_fill_band(void* ctx) {
    test_fill_band_t* b = (test_fill_band_t*)ctx;
    tsync_capture_fill((uint8_t*)b->copy, 1100 * 2, b->reference, 1100, &b->region, b->copy_marks, b->reference_marks, b->written);
}

/* A large capture is filled in tile-row bands on the resource workers (linux_d3d_target.c): the same pixels, marks and
 * counts as one fill of the whole region, the bands never sharing a tile row. */
/* The marked compare finds the bounding box of exactly the pixels a per-pixel reading of the tile kinds finds: marked tiles
 * against the unwritten value, claimed-only tiles of a lazy capture skipped, the rest against the reference. */
static void test_marked_compare_equals_pixels(void) {
    enum { MCW = 300, MCH = 150, CASES = 300 };
    static uint16_t copy[MCW * MCH], reference[MCW * MCH];
    static tsync_marks_t marks;
    static tsync_tiles_t fresh;
    unsigned seed = 777u;
    int wrong = 0, compared = 0;
    for (int c = 0; c < CASES; c++) {
        d3dt_rect_t region, naive = { 0, 0, 0, 0 }, box = { 0, 0, 0, 0 };
        const int lazy = c % 3 == 0;
        int found, naive_found = 0;
        seed = seed * 1664525u + 1013904223u;
        for (int i = 0; i < MCW * MCH; i++) {
            copy[i] = (uint16_t)(i * 31u + c);
            reference[i] = copy[i];
        }
        tsync_marks_reset(&marks, MCW, MCH);
        if (lazy) tsync_tiles_reset(&fresh, MCW, MCH);
        for (unsigned ty = 0; ty < marks.tiles_y; ty++)
            for (unsigned tx = 0; tx < marks.tiles_x; tx++) {
                const unsigned i = ty * TSYNC_MAX_TILES_X + tx;
                seed = seed * 1664525u + 1013904223u;
                if ((seed >> 20) % 3u == 0) {
                    d3dt_rect_t tile = { (long)tx * TSYNC_TILE, (long)ty * TSYNC_TILE, (long)(tx + 1) * TSYNC_TILE, (long)(ty + 1) * TSYNC_TILE };
                    marks.marked[i / 8] |= (uint8_t)(1u << (i % 8));
                    for (long y = tile.top; y < tile.bottom && y < MCH; y++)
                        for (long x = tile.left; x < tile.right && x < MCW; x++) copy[y * MCW + x] = TSYNC_UNWRITTEN;
                }
                if (lazy && (seed >> 22) % 2u == 0) {
                    d3dt_rect_t tile = { (long)tx * TSYNC_TILE, (long)ty * TSYNC_TILE, (long)(tx + 1) * TSYNC_TILE, (long)(ty + 1) * TSYNC_TILE };
                    tsync_tiles_claim(&fresh, &tile, count_rects, NULL);
                }
            }
        for (int n = (int)((seed >> 8) % 12u); n > 0; n--) {
            seed = seed * 1664525u + 1013904223u;
            copy[(seed >> 4) % (MCW * MCH)] ^= (uint16_t)(1u + (seed >> 24));
            seed = seed * 1664525u + 1013904223u;
            reference[(seed >> 4) % (MCW * MCH)] ^= 0x0101u;
        }
        seed = seed * 1664525u + 1013904223u;
        region.left = (long)((seed >> 8) % 200u);
        region.right = region.left + 1 + (long)((seed >> 16) % (unsigned)(MCW - region.left));
        seed = seed * 1664525u + 1013904223u;
        region.top = (long)((seed >> 8) % 100u);
        region.bottom = region.top + 1 + (long)((seed >> 16) % (unsigned)(MCH - region.top));
        for (long y = region.top; y < region.bottom; y++)
            for (long x = region.left; x < region.right; x++) {
                const unsigned tx = (unsigned)x / TSYNC_TILE, ty = (unsigned)y / TSYNC_TILE;
                const int mark = tsync_marked(&marks, tx, ty);
                int changed;
                if (lazy && !tsync_tile_claimed(&fresh, tx, ty)) continue;
                changed = mark ? copy[y * MCW + x] != TSYNC_UNWRITTEN : copy[y * MCW + x] != reference[y * MCW + x];
                if (!changed) continue;
                if (!naive_found) {
                    naive.left = x, naive.top = y, naive.right = x + 1, naive.bottom = y + 1;
                    naive_found = 1;
                    continue;
                }
                if (x < naive.left) naive.left = x;
                if (y < naive.top) naive.top = y;
                if (x + 1 > naive.right) naive.right = x + 1;
                if (y + 1 > naive.bottom) naive.bottom = y + 1;
            }
        found = tsync_changed_box_marked((const uint8_t*)copy, MCW * 2, reference, MCW, &region, lazy ? &fresh : NULL, &marks, &box);
        compared++;
        if (found != naive_found || (found && (box.left != naive.left || box.top != naive.top || box.right != naive.right || box.bottom != naive.bottom)))
            wrong++;
    }
    CHECK(wrong == 0, "the marked compare equals a per-pixel reading in %d random regions, marks and lazy tiles (%d differ)", compared, wrong);
}

static double bench_now_ns(void);

/* The compare of a whole 2560x1440 surface with half its tiles marked, against the same walk deciding every tile again on each
 * pixel row. */
static int per_row_tiles_compare(const uint16_t* copy, const uint16_t* reference, unsigned width, const d3dt_rect_t* region,
                                 const tsync_marks_t* marks, d3dt_rect_t* box) {
    d3dt_rect_t found = { 0, 0, 0, 0 };
    for (long y = region->top; y < region->bottom; y++) {
        const uint16_t* row = copy + (size_t)y * width;
        const uint16_t* keep = reference + (size_t)y * width;
        for (long x = region->left, end; x < region->right; x = end) {
            const unsigned ty = (unsigned)y / TSYNC_TILE;
            unsigned tx = (unsigned)x / TSYNC_TILE, first, stop;
            const int kind = tsync_marked(marks, tx, ty) ? 2 : 1;
            long next = (long)(tx + 1) * TSYNC_TILE;
            while (next < region->right && (tsync_marked(marks, (unsigned)next / TSYNC_TILE, ty) ? 2 : 1) == kind) next += TSYNC_TILE;
            end = next < region->right ? next : region->right;
            if (kind == 1 && d3dt_row_span(row + x, keep + x, (unsigned)(end - x), &first, &stop)) {
                d3dt_rect_t span = { x + (long)first, y, x + (long)stop, y + 1 };
                d3dt_rect_union(&found, &span);
            }
        }
    }
    *box = found;
    return !d3dt_rect_empty(&found);
}

static void test_marked_compare_cost(void) {
    enum { CW2 = 2560, CH2 = 1440 };
    static uint16_t copy[CW2 * CH2], reference[CW2 * CH2];
    static tsync_marks_t marks;
    const d3dt_rect_t all = { 0, 0, CW2, CH2 };
    d3dt_rect_t a = { 0, 0, 0, 0 }, b = { 0, 0, 0, 0 };
    double per_row = 1e9, hoisted = 1e9;
    int fa = 0, fb = 0;
    for (int i = 0; i < CW2 * CH2; i++) copy[i] = reference[i] = (uint16_t)(i * 2654435761u >> 12);
    tsync_marks_reset(&marks, CW2, CH2);
    for (unsigned ty = 0; ty < marks.tiles_y; ty++)
        for (unsigned tx = 0; tx < marks.tiles_x; tx++)
            if ((tx * 7u + ty * 3u) % 2u) {
                const unsigned i = ty * TSYNC_MAX_TILES_X + tx;
                marks.marked[i / 8] |= (uint8_t)(1u << (i % 8));
                for (unsigned y = ty * TSYNC_TILE; y < (ty + 1) * TSYNC_TILE && y < CH2; y++)
                    for (unsigned x = tx * TSYNC_TILE; x < (tx + 1) * TSYNC_TILE && x < CW2; x++) copy[(size_t)y * CW2 + x] = TSYNC_UNWRITTEN;
            }
    copy[700 * CW2 + 1000] ^= 1u;
    for (int rep = 0; rep < 7; rep++) {
        double t0 = bench_now_ns(), t1, t2;
        fa = per_row_tiles_compare(copy, reference, CW2, &all, &marks, &a);
        t1 = bench_now_ns();
        fb = tsync_changed_box_marked((const uint8_t*)copy, CW2 * 2, reference, CW2, &all, NULL, &marks, &b);
        t2 = bench_now_ns();
        if (t1 - t0 < per_row) per_row = t1 - t0;
        if (t2 - t1 < hoisted) hoisted = t2 - t1;
    }
    CHECK(fa == fb && a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom,
          "the per-row reading and the marked compare find the same box on the full surface");
    printf("linux_d3d_tests: full 2560x1440 marked compare, tiles decided per pixel row %.0f us, per tile row (tsync_changed_box_marked) %.0f us\n",
           per_row / 1e3, hoisted / 1e3);
}

static void test_banded_capture(void) {
    enum { BW = 1100, BH = 700 };
    static uint16_t copy[2][BW * BH], reference[2][BW * BH];
    static tsync_marks_t copy_marks[2], reference_marks[2];
    static const d3dt_rect_t regions[] = { { 0, 0, BW, BH }, { 7, 45, 1093, 671 }, { 0, 31, BW, 33 }, { 100, 640, 900, 700 } };
    const d3dt_rect_t written_box = { 200, 100, 520, 610 }, below = { 0, 0, BW, -1 };
    d3dt_rect_t bands[8];
    int bad_split = 0, bad_fill = 0, threads = rw_start(3);
    for (size_t k = 0; k < sizeof regions / sizeof regions[0]; k++) {
        const d3dt_rect_t* r = &regions[k];
        for (unsigned n = 1; n <= 6; n++) {
            const unsigned count = tsync_tile_bands(r, n, bands);
            long top = r->top;
            bad_split += count == 0 || count > n;
            for (unsigned i = 0; i < count; i++) {
                bad_split += bands[i].top != top || bands[i].bottom <= bands[i].top || bands[i].left != r->left || bands[i].right != r->right;
                bad_split += i + 1 < count && bands[i].bottom % TSYNC_TILE != 0;
                top = bands[i].bottom;
            }
            bad_split += top != r->bottom;
        }
    }
    CHECK(bad_split == 0 && tsync_tile_bands(&below, 4, bands) == 0, "tile bands cover the region in order and meet on tile rows (%d wrong)",
          bad_split);

    for (size_t k = 0; k < sizeof regions / sizeof regions[0]; k++) {
        for (unsigned n = 2; n <= 4; n++) {
            uint64_t whole[2], banded[2] = { 0, 0 };
            test_fill_band_t jobs[4];
            jpt_wp_job_t* handles[4] = { NULL };
            const unsigned count = tsync_tile_bands(&regions[k], n, bands);
            for (int s = 0; s < 2; s++) {
                for (int i = 0; i < BW * BH; i++) copy[s][i] = reference[s][i] = (uint16_t)(i * 7u);
                tsync_marks_reset(&copy_marks[s], BW, BH);
                tsync_marks_reset(&reference_marks[s], BW, BH);
                tsync_capture_fill((uint8_t*)copy[s], BW * 2, reference[s], BW, &regions[0], &copy_marks[s], &reference_marks[s], whole);
                for (long y = written_box.top; y < written_box.bottom; y++) copy[s][y * BW + 300 + y % 200] = 0x1234;
                tsync_marks_forget(&copy_marks[s], &written_box);
                tsync_marks_forget(&reference_marks[s], &bands[0]);
            }
            tsync_capture_fill((uint8_t*)copy[0], BW * 2, reference[0], BW, &regions[k], &copy_marks[0], &reference_marks[0], whole);
            for (unsigned i = 0; i < count; i++) {
                jobs[i].copy = copy[1], jobs[i].reference = reference[1];
                jobs[i].copy_marks = &copy_marks[1], jobs[i].reference_marks = &reference_marks[1];
                jobs[i].region = bands[i];
                if (i && rw_pool()) handles[i] = jpt_wp_submit(rw_pool(), 0, test_fill_band, &jobs[i]);
            }
            for (unsigned i = 0; i < count; i++) {
                if (!i || !handles[i]) test_fill_band(&jobs[i]);
                if (handles[i]) jpt_wp_wait(rw_pool(), handles[i]), jpt_wp_release(rw_pool(), handles[i]);
                banded[0] += jobs[i].written[0], banded[1] += jobs[i].written[1];
            }
            bad_fill += memcmp(copy[0], copy[1], sizeof copy[0]) != 0 || memcmp(reference[0], reference[1], sizeof reference[0]) != 0 ||
                        memcmp(copy_marks[0].marked, copy_marks[1].marked, sizeof copy_marks[0].marked) != 0 ||
                        memcmp(reference_marks[0].marked, reference_marks[1].marked, sizeof reference_marks[0].marked) != 0 ||
                        whole[0] != banded[0] || whole[1] != banded[1];
        }
    }
    CHECK(bad_fill == 0, "a capture in two to four tile bands%s sets the pixels, marks and counts one whole capture does (%d differ)",
          threads ? " on the workers" : "", bad_fill);
    rw_stop();
}

static void test_capture_marks(void) {
    static uint16_t copy[MW * MH], reference[MW * MH], wide_copy[9000], wide_reference[9000];
    static uint32_t out[MW * MH];
    static tsync_marks_t k, r, wide_k, wide_r;
    static tsync_tiles_t fresh;
    const d3dt_rect_t all = { 0, 0, MW, MH }, part = { 10, 10, 50, 50 }, quad = { 0, 0, 64, 64 }, t11 = { 32, 32, 64, 64 };
    const d3dt_rect_t t00 = { 0, 0, 32, 32 }, wide = { 0, 0, 9000, 1 };
    const long pitch = (long)MW * 2;
    d3dt_rect_t box, unmasked, apron;
    tsync_counts_t counts = { 0, 0 };
    uint64_t w[2];
    tsync_marks_reset(&k, MW, MH);
    tsync_marks_reset(&r, MW, MH);
    CHECK(k.usable && k.tiles_x == 4 && k.tiles_y == 3 && !tsync_marked(&k, 0, 0), "a %ux%u map: 4x3 tiles, none marked", MW, MH);
    fill_pattern(copy, reference);
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &all, &k, &r, w);
    CHECK(w[0] == MW * MH && w[1] == MW * MH && all_unwritten(copy, &all) && all_unwritten(reference, &all), "a first capture sets every pixel");
    CHECK(tsync_marked(&k, 3, 2) && tsync_marked(&r, 3, 2) && tsync_marked(&k, 0, 0), "and marks every tile, the partial edge ones too");
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &all, &k, &r, w);
    CHECK(w[0] == 0 && w[1] == 0, "a second sets nothing (%llu, %llu)", (unsigned long long)w[0], (unsigned long long)w[1]);

    copy[40 * MW + 40] = 0x1234;
    tsync_marks_forget(&k, &(d3dt_rect_t){ 40, 40, 41, 41 });
    CHECK(!tsync_marked(&k, 1, 1) && tsync_marked(&r, 1, 1) && tsync_marked(&k, 0, 1), "a write forgets its tile in its array only");
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &all, &k, &r, w);
    CHECK(w[0] == 32 * 32 && w[1] == 0 && copy[40 * MW + 40] == TSYNC_UNWRITTEN, "the next capture sets that tile of the copy (%llu, %llu)",
          (unsigned long long)w[0], (unsigned long long)w[1]);

    tsync_marks_forget(&k, NULL);
    tsync_marks_forget(&r, NULL);
    fill_pattern(copy, reference);
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &part, &k, &r, w);
    CHECK(w[0] == 40 * 40 && w[1] == 40 * 40 && !tsync_marked(&k, 0, 0) && !tsync_marked(&k, 1, 1), "a capture that covers no whole tile marks none");
    CHECK(all_unwritten(copy, &part) && copy[9 * MW + 9] == (uint16_t)((9 * MW + 9) * 7 + 1), "and sets only its rectangle");
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &quad, &k, &r, w);
    CHECK(w[0] == 64 * 64 && tsync_marked(&k, 1, 1) && tsync_marked(&r, 0, 0) && !tsync_marked(&k, 2, 0), "a tile-aligned one marks its four");

    /* With the reference marked the copy is compared with the mark: the same box as the full compare. */
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &all, &k, &r, w);
    copy[5 * MW + 5] = 0x1234;
    copy[65 * MW + 90] = 0x4321;
    tsync_marks_forget(&r, &(d3dt_rect_t){ 96, 0, 100, 32 });
    reference[3 * MW + 97] = 0x0F0F;
    CHECK(tsync_changed_box_marked((const uint8_t*)copy, pitch, reference, MW, &all, NULL, &r, &box) &&
              tsync_changed_box((const uint8_t*)copy, pitch, reference, MW, &all, &unmasked) && box.left == unmasked.left &&
              box.top == unmasked.top && box.right == unmasked.right && box.bottom == unmasked.bottom,
          "marked compare (%ld,%ld)-(%ld,%ld), full compare (%ld,%ld)-(%ld,%ld)", box.left, box.top, box.right, box.bottom, unmasked.left,
          unmasked.top, unmasked.right, unmasked.bottom);
    CHECK(box.left == 5 && box.top == 3 && box.right == 98 && box.bottom == 66, "both find all three differences");
    CHECK(tsync_tiles_reset(&fresh, MW, MH), "a fresh map");
    tsync_tiles_claim(&fresh, &t00, count_rects, NULL);
    CHECK(tsync_changed_box_marked((const uint8_t*)copy, pitch, reference, MW, &all, &fresh, &r, &box) && box.left == 5 && box.right == 6 &&
              box.top == 5 && box.bottom == 6,
          "a lazy capture compares only its tiles");
    CHECK(!tsync_changed_box_marked((const uint8_t*)copy, pitch, reference, MW, &t11, NULL, &r, &box), "an unchanged region finds nothing");

    /* A composite: what it synced is marked only where the copy was; what it found unchanged takes either mark. */
    tsync_marks_forget(&k, NULL);
    tsync_marks_forget(&r, NULL);
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &all, &k, &r, w);
    tsync_marks_forget(&k, &t11);
    tsync_marks_forget(&k, &t00);
    copy[40 * MW + 40] = 0x1111;
    CHECK(tsync_changed_box_marked((const uint8_t*)copy, pitch, reference, MW, &all, NULL, &r, &box) && box.left == 40 && box.top == 40,
          "the written pixel");
    apron = d3dt_overlay_upload_rect(&box, MW, MH);
    tsync_overlay_box((const uint8_t*)copy, pitch, reference, MW, &apron, out, &counts);
    tsync_marks_compared(&k, &r, &all, NULL, &apron);
    CHECK(!tsync_marked(&k, 1, 1) && !tsync_marked(&r, 1, 1) && reference[40 * MW + 40] == 0x1111, "the synced tile is marked in neither");
    CHECK(tsync_marked(&k, 0, 0) && tsync_marked(&r, 0, 0) && tsync_marked(&k, 3, 2), "an unchanged tile the Lock forgot is marked again");
    tsync_capture_fill((uint8_t*)copy, pitch, reference, MW, &all, &k, &r, w);
    CHECK(w[0] == 32 * 32 && w[1] == 32 * 32 && copy[40 * MW + 40] == TSYNC_UNWRITTEN && reference[40 * MW + 40] == TSYNC_UNWRITTEN,
          "so a capture sets that tile only (%llu, %llu)", (unsigned long long)w[0], (unsigned long long)w[1]);
    tsync_marks_forget(&k, &t00);
    tsync_marks_compared(&k, &r, &(d3dt_rect_t){ 0, 0, 16, 16 }, NULL, NULL);
    CHECK(!tsync_marked(&k, 0, 0), "a compare of part of a tile proves nothing");
    tsync_marks_compared(&k, &r, &all, &fresh, NULL);
    CHECK(tsync_marked(&k, 0, 0), "a lazy compare marks its own tiles");
    tsync_marks_forget(&k, &t11);
    tsync_marks_compared(&k, &r, &all, &fresh, NULL);
    CHECK(!tsync_marked(&k, 1, 1), "and no other");

    tsync_marks_reset(&wide_k, 9000, 1);
    tsync_marks_reset(&wide_r, 9000, 1);
    for (unsigned i = 0; i < 9000; i++) wide_copy[i] = 1, wide_reference[i] = 2;
    tsync_capture_fill((uint8_t*)wide_copy, 9000 * 2, wide_reference, 9000, &wide, &wide_k, &wide_r, w);
    CHECK(!wide_k.usable && w[0] == 9000 && w[1] == 9000 && wide_copy[8999] == TSYNC_UNWRITTEN, "a surface past the map is always set whole");
    tsync_capture_fill((uint8_t*)wide_copy, 9000 * 2, wide_reference, 9000, &wide, &wide_k, &wide_r, w);
    CHECK(w[0] == 9000 && !tsync_marked(&wide_k, 0, 0), "and never marked");
}

static void test_hybrid(void) {
    uint32_t pitch = 0, va, fx = scratch(100), r = scratch(16), box4[4] = { 0, 0, W, H };
    const lx_virtual_state_t* v = lx_virtual_state();
    const long poly[4] = { 100, 50, 120, 70 };
    lx_d3d_stats_t before, after;
    unsigned presents, scenes;

    CHECK(clear_all(0xFF0000FFu) == OK && G.clear_argb == 0xFF0000FFu && G.scissor[0] == 0, "Clear2");
    G.reads = 0;
    va = lock(s_back, &pitch);
    CHECK(va && *pixels(va, 2) == 0x001F && G.reads == 0, "a Lock after a clear needs no readback (0x%04X)", *pixels(va, 2));
    com(s_back, S_UNLOCK, 2, 0u);

    draw();
    G.scene = 0x4321;
    va = lock(s_back, &pitch);
    CHECK(G.reads == 1 && *pixels(va + 10 * pitch + 20, 2) == 0x4321, "a Lock after a draw reads the scene back");
    *pixels(va + 60 * pitch + 2 * 200, 2) = 0xFFFF;
    com(s_back, S_UNLOCK, 2, 0u);
    G.overlays = G.opaque_overlays = 0;
    draw();
    CHECK(G.overlays == 1 && G.overlay.x <= 200 && G.overlay.x + (int32_t)G.overlay.w > 200 && G.overlay.y <= 60 && G.overlay.w <= 3 && G.overlay.h <= 3 && G.opaque_overlays == 0,
          "the next draw composites only what the CPU wrote (%d,%d %ux%u)", G.overlay.x, G.overlay.y, G.overlay.w, G.overlay.h);

    G.reads = G.overlays = 0;
    lx_d3d_water_row();
    va = lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    draw();
    CHECK(va && G.reads == 0 && G.overlays == 0, "the Lock after the water's rows touches nothing");
    va = lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    CHECK(G.reads == 1, "the one after it does");
    draw();

    G.reads = G.overlays = 0;
    lx_d3d_stats(&before);
    lx_d3d_cpu_polygon(s_back, poly, 0, 0, NULL);
    va = lock(s_back, &pitch);
    for (uint32_t y = 55; y < 60; y++) *pixels(va + y * pitch + 2 * 105, 2) = 0x07E0;
    com(s_back, S_UNLOCK, 2, 0u);
    lx_d3d_cpu_polygon_done();
    draw();
    lx_d3d_stats(&after);
    CHECK(G.reads == 0 && G.overlays == 1 && after.cpu_polygons == before.cpu_polygons + 1 && G.overlay.x >= 100 && G.overlay.x + (int32_t)G.overlay.w <= 121,
          "a polygon the game rasterises reaches the GPU without a readback (%u reads, %d..%d)", G.reads, G.overlay.x, G.overlay.x + (int)G.overlay.w);
    lx_d3d_cpu_polygon(s_back, poly, 0, 1, NULL);
    va = lock(s_back, &pitch);
    CHECK(G.reads == 1 && *pixels(va + 60 * pitch + 2 * 110, 2) == 0x4321, "one that reads what is under it gets its box");
    com(s_back, S_UNLOCK, 2, 0u);
    lx_d3d_cpu_polygon_done();
    draw();

    gp_copy_out(r, box4, sizeof box4);
    gp_write_u32(fx, 100), gp_write_u32(fx + 80, 0xF800);
    G.clears = 0;
    CHECK(com(s_back, S_BLT, 6, r, 0u, 0u, 0x1000400u, fx) == OK && G.clears == 1 && G.clear_argb == 0xFFFF0000u, "a colour fill of the target is a clear (0x%08X)", G.clear_argb);
    draw();

    lx_d3d_set_view(scene_shown, NULL);
    com(s_dev, DV_END, 1);
    presents = v->presents, scenes = v->scene_presents;
    G.reads = 0;
    CHECK(com(s_front, S_FLIP, 3, 0u, 1u) == OK && v->scene_presents == scenes + 1 && v->presents == presents && G.reads == 0 && G.ao_level == 2 && G.ao_gameplay == 1,
          "Flip shows the GPU's scene, with ambient occlusion, and reads nothing back");
    va = lock(s_front, &pitch);
    CHECK(va && G.last_reads == 1 && *pixels(va, 2) == 0x1111, "the front buffer of such a frame is the last scene");
    com(s_front, S_UNLOCK, 2, 0u);
    va = lock(s_front, &pitch);
    com(s_front, S_UNLOCK, 2, 0u);
    CHECK(G.last_reads == 1, "read once");

    com(s_dev, DV_BEGIN, 1);
    draw();
    com(s_dev, DV_END, 1);
    s_shown = 0;
    presents = v->presents, scenes = v->scene_presents;
    G.reads = 0;
    G.scene = 0x2222;
    CHECK(com(s_front, S_FLIP, 3, 0u, 1u) == OK && v->presents > presents && v->scene_presents == scenes && G.reads == 1, "under a menu the CPU's picture is complete and shown");
    va = lock(s_front, &pitch);
    CHECK(*pixels(va + 5 * pitch, 2) == 0x2222, "with the scene in it (0x%04X)", *pixels(va + 5 * pitch, 2));
    com(s_front, S_UNLOCK, 2, 0u);
    s_shown = 1;
    va = lock(s_back, &pitch);
    *pixels(va, 2) = 0xABCD;
    com(s_back, S_UNLOCK, 2, 0u);
    presents = v->presents;
    com(s_front, S_FLIP, 3, 0u, 1u);
    CHECK(v->presents == presents + 1, "a frame with no draws is the CPU's");
    com(s_dev, DV_BEGIN, 1);
    G.opaque_overlays = 0;
    draw();
    CHECK(G.opaque_overlays == 1, "the first draw after it starts from that picture");
}

static void triangle(gpu_texture_polygon_t* p, float x, float y, uint32_t origin_bytes) {
    memset(p, 0, sizeof *p);
    p->count = 3;
    p->x[0] = x, p->y[0] = y, p->x[1] = x + 40.0f, p->y[1] = y, p->x[2] = x + 20.0f, p->y[2] = y + 30.0f;
    p->plane[3][0] = x, p->plane[3][1] = y;
    p->origin_bytes = origin_bytes;
}

/* A software polygon the GPU draws in place of its spans (gpu_polygons.c): in the surface's pixels, ordered after the CPU
 * polygons of the run it overlaps, refused while another Lock holds the screen. */
static void test_gpu_polygon(void) {
    const long cpu_box[4] = { 300, 200, 320, 220 };
    gpu_texture_polygon_t p;
    lx_d3d_stats_t before, after;
    uint32_t pitch = 0, va;
    va = lock(s_back, &pitch);
    com(s_back, S_UNLOCK, 2, 0u);
    CHECK(va && pitch >= W * 2, "the back buffer's pitch (%u)", pitch);

    triangle(&p, 10.0f, 10.0f, 4u * pitch + 2u * 8u);
    p.depth_test = 1;
    p.depth[1] = 0.25f;
    G.poly_prepares = G.poly_draws = 0;
    lx_d3d_stats(&before);
    CHECK(lx_d3d_texture_polygon_prepare(s_back, &p) == GPU_POLYGON_READY && G.poly_prepares == 1, "an unlocked screen takes the polygon");
    CHECK(G.poly.origin_bytes == 0 && G.poly.x[0] == 18.0f && G.poly.y[0] == 14.0f && G.poly.x[1] == 58.0f,
          "its vertices reach the renderer in the surface's pixels (%.1f, %.1f)", G.poly.x[0], G.poly.y[0]);
    CHECK(lx_d3d_texture_polygon(s_back, &p) == 1 && G.poly_draws == 1 && G.poly.plane[3][0] == 18.0f && G.poly.plane[3][1] == 14.0f,
          "and its planes' origin with them (%.1f, %.1f)", G.poly.plane[3][0], G.poly.plane[3][1]);
    CHECK(G.poly.depth_test && G.poly.depth[1] == 0.25f, "its depth reaches the renderer as it is");
    lx_d3d_stats(&after);
    CHECK(after.gpu_polygons == before.gpu_polygons + 1, "counted as a GPU polygon");
    CHECK(lx_d3d_texture_polygon(s_back, &p) == 0 && G.poly_draws == 1, "one draw per preparation");

    lx_d3d_cpu_polygon(s_back, cpu_box, 0, 0, NULL);
    va = lock(s_back, &pitch);
    for (uint32_t y = 205; y < 210; y++) *pixels(va + y * pitch + 2 * 305, 2) = 0x07E0;
    triangle(&p, 295.0f, 195.0f, 0);
    G.overlays = 0;
    CHECK(lx_d3d_texture_polygon_prepare(s_back, &p) == GPU_POLYGON_READY && G.overlays == 1,
          "the CPU polygons of the run it overlaps reach the GPU (%u overlays)", G.overlays);
    CHECK(lx_d3d_texture_polygon(s_back, &p) == 1 && G.overlay_seq < G.poly_seq, "before the polygon is drawn");
    triangle(&p, 500.0f, 400.0f, 0);
    G.overlays = 0;
    CHECK(lx_d3d_texture_polygon_prepare(s_back, &p) == GPU_POLYGON_READY && G.overlays == 0 && lx_d3d_texture_polygon(s_back, &p) == 1,
          "one clear of the run keeps it as it is");
    com(s_back, S_UNLOCK, 2, 0u);
    lx_d3d_cpu_polygon_done();

    va = lock(s_back, &pitch);
    G.poly_prepares = 0;
    CHECK(lx_d3d_texture_polygon_prepare(s_back, &p) == GPU_POLYGON_BUSY && G.poly_prepares == 0, "a screen another Lock holds refuses it");
    CHECK(lx_d3d_texture_polygon(s_back, &p) == 0, "and draws nothing");
    com(s_back, S_UNLOCK, 2, 0u);
    CHECK(lx_d3d_texture_polygon_prepare(s_z, &p) == GPU_POLYGON_NO_TARGET, "a surface that is no target refuses it");
    p.count = 2;
    CHECK(lx_d3d_texture_polygon_prepare(s_back, &p) == GPU_POLYGON_NO_RESOURCES, "so does a polygon of two vertices");
    draw();
}

/* The depth a software polygon carries to the GPU: its 16-bit codes, the pixels its outline gives them to, and the texels
 * that hold both. */
static void test_polygon_shapes(void) {
    enum { SW = 61, SH = 40 };
    static uint16_t codes[SW * SH];
    const d3dt_rect_t all = { 10, 5, 10 + SW, 5 + SH }, over = { 30, 20, 34, 24 };
    const float x[4] = { 12.0f, 60.0f, 50.0f, 20.0f }, y[4] = { 8.0f, 14.0f, 40.0f, 36.0f };
    float depth[4], many[TSYNC_SHAPE_VERTICES + 1u] = { 0 };
    uint32_t texels[3] = { 0xFF00FF00u, 0u, 0xFFFF0000u };
    const uint16_t texel_codes[3] = { 0xF000, 0xF000, TSYNC_DEPTH_PASS };
    tsync_shape_t shapes[2];
    unsigned unordered = 0, wrong_inside = 0, wrong_outside = 0, inside = 0, outside = 0, wrong_over = 0, wrong_near = 0;
    CHECK(tsync_depth_code(0.25f) == 0xF000 && tsync_depth_code(0.75f) == 0xFC00, "the codes the shaders decode (%04X, %04X)",
          tsync_depth_code(0.25f), tsync_depth_code(0.75f));
    CHECK(tsync_depth_code(0.0f) == 1 && tsync_depth_code(-1.0f) == 1 && tsync_depth_code(1.0f) == 0xFFFE && tsync_depth_code(2.0f) == 0xFFFE &&
              tsync_depth_decode(TSYNC_DEPTH_PASS) == 1.0f,
          "depths outside the range stay in it, below the one that always passes");
    for (uint32_t c = 1; c < 0xFFFEu; c++)
        unordered += tsync_depth_code(tsync_depth_decode((uint16_t)c)) != c || !(tsync_depth_decode((uint16_t)c) < tsync_depth_decode((uint16_t)(c + 1u)));
    CHECK(!unordered, "every code is its own depth and nearer than the one before (%u are not)", unordered);

    for (int i = 0; i < 4; i++) depth[i] = 0.2f + 0.004f * x[i] + 0.002f * y[i];
    CHECK(tsync_shape_make(&shapes[0], &all, x, y, depth, 4) && shapes[0].count == 4, "a polygon with depth");
    tsync_shape_codes(codes, &all, shapes, 1);
    for (int row = 0; row < SH; row++)
        for (int col = 0; col < SW; col++) {
            const double px = col + 10.5, py = row + 5.5, want = 0.2 + 0.004 * px + 0.002 * py;
            const uint16_t code = codes[row * SW + col];
            double edge = 1e9;
            for (int i = 0; i < 4; i++) {
                const double dx = (double)x[(i + 1) & 3] - x[i], dy = (double)y[(i + 1) & 3] - y[i];
                const double d = (dx * (py - y[i]) - dy * (px - x[i])) / sqrt(dx * dx + dy * dy);
                if (d < edge) edge = d;
            }
            if (edge > 0.75) {
                const double got = tsync_depth_decode(code);
                inside++;
                wrong_inside += code == TSYNC_DEPTH_PASS || got < want - 1e-5 || got > want + 4e-4;
            } else if (edge < -4.0) {
                outside++;
                wrong_outside += code != TSYNC_DEPTH_PASS;
            }
        }
    CHECK(inside > 500 && outside > 100 && !wrong_inside && !wrong_outside,
          "the plane's depth inside the outline, rounded to the nearer, and none outside (%u of %u, %u of %u wrong)", wrong_inside, inside,
          wrong_outside, outside);
    CHECK(!tsync_shape_make(&shapes[1], &over, NULL, NULL, NULL, 0) && !shapes[1].count, "a box without depth");
    tsync_shape_codes(codes, &all, shapes, 2);
    for (int row = 15; row < 19; row++)
        for (int col = 20; col < 24; col++) wrong_over += codes[row * SW + col] != TSYNC_DEPTH_PASS;
    CHECK(!wrong_over && codes[15 * SW + 25] != TSYNC_DEPTH_PASS, "what is written over it later decides those pixels");

    for (int i = 0; i < 4; i++) depth[i] = 0.1f + 0.1f * (x[i] - 12.0f);
    CHECK(tsync_shape_make(&shapes[0], &all, x, y, depth, 4) && shapes[0].count == 4, "a polygon that reaches the eye");
    tsync_shape_codes(codes, &all, shapes, 1);
    for (int col = 6; col < 40; col++) {
        const double want = 0.1 + 0.1 * (col + 10.5 - 12.0), got = tsync_depth_decode(codes[10 * SW + col]);
        wrong_near += want < 0.99 ? got < want - 1e-5 || got > want + 4e-4 : codes[10 * SW + col] != 0xFFFE;
    }
    CHECK(!wrong_near, "has the plane's depth until a pixel reaches the limit (%u pixels wrong)", wrong_near);

    depth[2] = 0.0f;
    CHECK(!tsync_shape_make(&shapes[0], &all, x, y, depth, 4) && !shapes[0].count && shapes[0].box.right == all.right,
          "a vertex without a depth leaves the polygon without one");
    CHECK(!tsync_shape_make(&shapes[0], &all, many, many, many, TSYNC_SHAPE_VERTICES + 1u) && !shapes[0].count, "so do too many vertices");

    tsync_depth_pack(texels, texel_codes, 3);
    CHECK(texels[0] == 0xF00007E0u && texels[1] == 0 && texels[2] == 0xFFFFF800u, "packed texels (%08X, %08X, %08X)", texels[0], texels[1], texels[2]);
    tsync_depth_unpack(texels, 3);
    CHECK(texels[0] == 0xFF00FF00u && texels[1] == 0 && texels[2] == 0xFFFF0000u, "and back (%08X, %08X, %08X)", texels[0], texels[1], texels[2]);
}

static void fill_pixels(uint32_t va, uint32_t pitch, uint32_t left, uint32_t top, uint32_t right, uint32_t bottom, uint16_t colour) {
    for (uint32_t y = top; y < bottom; y++)
        for (uint32_t x = left; x < right; x++) *pixels(va + y * pitch + 2u * x, 2) = colour;
}

/* A renderer that tests software polygons against the scene's depth takes their pixels with the depth of the polygon that
 * wrote them; pixels of nothing with a depth go as before. */
static void test_polygon_depth(void) {
    const long box[4] = { 100, 50, 201, 151 }, label[4] = { 120, 60, 126, 66 };
    const lx_polygon_shape_t shape = { 3, { 100.0f, 200.0f, 100.0f }, { 50.0f, 50.0f, 150.0f }, { 0.5f, 0.25f, 0.5f } };
    lx_polygon_shape_t flat = shape;
    lx_gpu_ops_t ops = k_ops;
    uint32_t pitch = 0, va;
    float got;
    ops.overlay_depth = g_overlay_depth;
    CHECK(!lx_d3d_polygon_depth(), "a renderer without the operation tests nothing");
    lx_d3d_set_gpu(&ops);
    CHECK(lx_d3d_polygon_depth(), "one with it does");
    clear_all(0xFF0000FFu);
    draw();

    G.overlays = G.depth_overlays = 0;
    lx_d3d_cpu_polygon(s_back, box, 0, 0, &shape);
    va = lock(s_back, &pitch);
    CHECK(va != 0, "the polygon's raster is locked");
    if (!va) return;
    fill_pixels(va, pitch, 110, 60, 130, 70, 0x07E0);
    lx_d3d_cpu_polygon(s_back, label, 0, 0, NULL);
    fill_pixels(va, pitch, 120, 60, 126, 66, 0xF800);
    com(s_back, S_UNLOCK, 2, 0u);
    lx_d3d_cpu_polygon_done();
    draw();
    got = tsync_depth_decode((uint16_t)(overlay_at(115, 65) >> 16));
    CHECK(G.depth_overlays == 1 && G.overlays == 0, "the run's pixels go with their depth (%u with, %u without)", G.depth_overlays, G.overlays);
    CHECK((overlay_at(115, 65) & 0xFFFFu) == 0x07E0 && got > 0.4612f && got < 0.4615f, "the pixel and its polygon's depth there (%08X, %f)",
          overlay_at(115, 65), (double)got);
    CHECK(overlay_at(122, 63) == 0xFFFFF800u, "a polygon without depth drawn over it always passes (%08X)", overlay_at(122, 63));
    CHECK(overlay_at(109, 65) == 0, "nothing where nothing was written (%08X)", overlay_at(109, 65));

    for (int pass = 0; pass < 4; pass++) {
        static const char* const k_why[4] = { "the renderer refuses it", "the polygon has no depth", "a vertex has none", "there are too many polygons" };
        const lx_polygon_shape_t* with = pass == 1 ? NULL : pass == 2 ? &flat : &shape;
        flat.depth[1] = 0.0f;
        G.refuse_depth = pass == 0;
        G.overlays = G.depth_overlays = 0;
        lx_d3d_cpu_polygon(s_back, box, 0, 0, with);
        va = lock(s_back, &pitch);
        fill_pixels(va, pitch, 110, 60, 130, 70, 0x07E0);
        for (int i = 0; pass == 3 && i < 1100; i++) lx_d3d_cpu_polygon(s_back, box, 0, 0, with);
        com(s_back, S_UNLOCK, 2, 0u);
        lx_d3d_cpu_polygon_done();
        draw();
        CHECK(G.overlays == 1 && G.depth_overlays == 0 && overlay_at(115, 65) == d3dt_rgb565_to_bgra(0x07E0), "drawn over everything when %s (%08X)",
              k_why[pass], overlay_at(115, 65));
    }
    G.refuse_depth = 0;
    lx_d3d_set_gpu(&k_ops);
}

/* The game's WM_PAINT handler draws a scene and never shows it, and the game clears only after a Flip. */
static void test_unpresented_paint(void) {
    const uint32_t at = scratch(16), r[4] = { 0, 0, W, H };
    unsigned long long draws;
    unsigned clears;
    CHECK(clear_all(0xFF102030u) == OK, "the frame's clear");
    gp_copy_out(at, r, sizeof r);
    CHECK(com(s_vp, VP_CLEAR2, 7, 1u, at, 2u, 0u, f2u(0.5f), 0u) == OK && G.clear_z == 0.5f, "a clear of the depth alone");
    clears = G.clears;
    draws = lx_d3d_paint_begin();
    CHECK(!lx_d3d_paint_end(draws) && G.clears == clears, "a WM_PAINT that draws nothing changes nothing");
    draws = lx_d3d_paint_begin();
    draw();
    G.clear_argb = 0;
    CHECK(lx_d3d_paint_end(draws) && G.clears == clears + 1 && G.clear_argb == 0xFF102030u && G.clear_depth && G.clear_z == 0.0f,
          "one that draws leaves the target as the frame's clear did (%08X, depth %f)", G.clear_argb, (double)G.clear_z);
    draw();
}

static double bench_now_ns(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* The game's draw: a textured four-vertex fan through the device method, many times with the same states. */
static void test_draw_cost(void) {
    enum { DRAWS = 20000 };
    const uint32_t tex = texture(TEXTURE_VIDEO, 64, 64), face = texture_face(tex), at = vertices(10, 20, 0.5f, 0x80FF0000u, 0x40112233u);
    const unsigned before = G.guest_draws;
    double t0, t1, t2, off0, off1;
    lx_draw_chain_t chain_before, chain_after;
    lx_d3d_set_gpu(&k_guest_ops);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, face);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    t0 = bench_now_ns();
    for (int i = 0; i < DRAWS; i++) com(s_dev, DV_GETRS, 3, (uint32_t)RS_ZENABLE, s_out);
    t1 = bench_now_ns();
    off0 = bench_now_ns();
    for (int i = 0; i < DRAWS; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    off1 = bench_now_ns();
    fm_set_deep(1);
    lx_target_draw_chain(&chain_before);
    for (int i = 0; i < DRAWS; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    t2 = bench_now_ns();
    lx_target_draw_chain(&chain_after);
    fm_set_deep(0);
    {
        const unsigned long long sampled = chain_after.sampled - chain_before.sampled;
        const double stages = (chain_after.validate_ms - chain_before.validate_ms) + (chain_after.prepare_ms - chain_before.prepare_ms) +
                              (chain_after.submit_ms - chain_before.submit_ms);
        CHECK(chain_after.draws - chain_before.draws == DRAWS + 0u && sampled >= DRAWS / LX_DRAW_CHAIN_SAMPLE - 1u && sampled <= DRAWS / LX_DRAW_CHAIN_SAMPLE + 1u,
              "one draw in %u is timed through the host chain (%llu of %llu)", LX_DRAW_CHAIN_SAMPLE, sampled, chain_after.draws - chain_before.draws);
        /* The sampled stages are parts of the loop's own time on any machine; their scaled estimate is not bounded by it. */
        CHECK(chain_after.validate_ms > chain_before.validate_ms && chain_after.prepare_ms > chain_before.prepare_ms &&
                  chain_after.submit_ms > chain_before.submit_ms && stages <= (t2 - off1) / 1e6,
              "every stage has time and the stages of the sampled draws fit inside the loop (%.3f ms of %.3f ms, 1 in %u timed)",
              stages, (t2 - off1) / 1e6, LX_DRAW_CHAIN_SAMPLE);
    }
    CHECK(G.guest_draws == before + 2 * DRAWS + 1 && G.state.has_texture && G.count == 4, "every draw of the run reaches the renderer (%u)",
          G.guest_draws - before);
    printf("linux_d3d_tests: DrawPrimitive through the device method %.0f ns per call, of it the method call itself %.0f ns (%d draws)\n",
           (off1 - off0) / DRAWS, (t1 - t0) / DRAWS, DRAWS);
    printf("linux_d3d_tests: deep telemetry costs %.1f ns per draw (%.0f ns with it off, %.0f ns on, one draw in %u timed)\n",
           ((t2 - off1) - (off1 - off0)) / DRAWS, (off1 - off0) / DRAWS, (t2 - off1) / DRAWS, LX_DRAW_CHAIN_SAMPLE);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(face, TX_RELEASE, 1), com(tex, S_RELEASE, 1);
    lx_d3d_set_gpu(&k_ops);
}

/* ---- batched draws ---- */

enum { LIST = 4, STRIP = 5 };

static uint32_t polygon(uint32_t n, float x, float y, float z, uint32_t diffuse) {
    const uint32_t at = scratch(n * 32u);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t v[8] = { f2u(x + (float)i * 3.0f), f2u(y + (float)(i * i)), f2u(z), f2u(0.5f), diffuse + i, 0x40112233u,
                                f2u(0.125f * (float)i), f2u(0.5f) };
        gp_copy_out(at + i * 32u, v, sizeof v);
    }
    return at;
}

typedef struct {
    uint32_t fan, strip, list, small_fan;
    uint32_t face_a, face_b;
} scene_t;

static void run_scene(const scene_t* s) {
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, s->face_a);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->fan, 5u, 0x1Cu);
    com(s_dev, DV_DRAW, 6, STRIP, FVF_TLVERTEX, s->strip, 6u, 0x1Cu);
    com(s_dev, DV_DRAW, 6, LIST, FVF_TLVERTEX, s->list, 6u, 0x1Cu);
    com(s_dev, DV_SETRS, 3, (uint32_t)RS_ZWRITE, 1u);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->small_fan, 3u, 0x1Cu);
    com(s_dev, DV_SETTEXTURE, 3, 0u, s->face_b);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->fan, 5u, 0x1Cu);
    com(s_dev, DV_DRAW, 6, STRIP, FVF_TLVERTEX, s->strip, 4u, 0x1Cu);
    blend(1);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->small_fan, 4u, 0x1Cu);
    com(s_dev, DV_DRAW, 6, LIST, FVF_TLVERTEX, s->list, 3u, 0x1Cu);
    blend(0);
    com(s_dev, DV_SETTEXTURE, 3, 0u, s->face_a);
    com(s_dev, DV_SETTSS, 4, 0u, 12u, 3u);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->fan, 4u, 0x1Cu);
    com(s_dev, DV_SETTSS, 4, 0u, 12u, 1u);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->small_fan, 3u, 0x1Cu);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->fan, 5u, 0x1Cu);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->fan, 4u, 0x1Cu);
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
}

static void test_batched_equals_direct(const lx_gpu_ops_t* ops) {
    scene_t s;
    uint64_t direct_hash;
    unsigned long long direct_tris, direct_calls;
    unsigned calls_before;
    lx_d3d_stats_t st;
    const uint32_t tex_a = texture(TEXTURE_VIDEO, 64, 64), tex_b = texture(TEXTURE_VIDEO, 32, 32);
    s.face_a = texture_face(tex_a);
    s.face_b = texture_face(tex_b);
    s.fan = polygon(5, 10, 20, 0.5f, 0x80FF0000u);
    s.strip = polygon(6, 30, 40, 0.25f, 0x80FF0000u);
    s.list = polygon(6, 50, 60, 0.75f, 0x8000FF00u);
    s.small_fan = polygon(4, 70, 80, 0.125f, 0x800000FFu);
    lx_d3d_set_gpu(ops);
    lx_d3d_set_draw_batching(0);
    run_scene(&s);
    G.log = 1;
    G.hash = 1469598103934665603ull;
    G.tris = 0;
    calls_before = G.guest_draws + G.tl_draws;
    run_scene(&s);
    direct_hash = G.hash, direct_tris = G.tris, direct_calls = G.guest_draws + G.tl_draws - calls_before;
    lx_d3d_set_draw_batching(1);
    G.hash = 1469598103934665603ull;
    G.tris = 0;
    calls_before = G.guest_draws + G.tl_draws;
    run_scene(&s);
    lx_d3d_set_draw_batching(0);
    G.log = 0;
    CHECK(direct_tris > 0 && G.tris == direct_tris, "batched draws reach the renderer as the same triangles (%llu and %llu)", direct_tris, G.tris);
    CHECK(G.hash == direct_hash, "in the same order, with the same state, texture and scissor (%s)", ops->name);
    CHECK(G.guest_draws + G.tl_draws - calls_before < direct_calls, "in fewer renderer calls (%u against %llu)", G.guest_draws + G.tl_draws - calls_before,
          direct_calls);
    lx_target_flush_draws();
    lx_d3d_stats(&st);
    CHECK(st.batched_draws >= 12 && st.batch_groups >= 5 && st.batch_flushes >= 1, "the batch counts its draws, groups and flushes (%llu, %llu, %llu)",
          st.batched_draws, st.batch_groups, st.batch_flushes);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(s.face_a, TX_RELEASE, 1), com(tex_a, S_RELEASE, 1), com(s.face_b, TX_RELEASE, 1), com(tex_b, S_RELEASE, 1);
    lx_d3d_set_gpu(&k_ops);
}

static int g_shade_ready_value;
static uint32_t g_shade_count, g_shade_fogs;
static int g_shade_ready(void) { return g_shade_ready_value; }
static void g_shade_fog(const float* tables, const float* params, uint32_t count) {
    (void)tables, (void)params;
    g_shade_fogs = count;
}
static void g_shade_materials(const uint32_t (*materials)[4], uint32_t count) {
    (void)materials;
    g_shade_count = count;
}

/* A marked draw reaches a renderer that computes colours with its words untouched and the state shaded; every other
 * route gets the colours written into the guest's vertices first. */
static void test_shaded_draws(void) {
    lx_gpu_ops_t ops = k_guest_ops;
    uint32_t at, want[8], got[8], words[8];
    float scale = 0.5f;
    ops.shade_ready = g_shade_ready;
    ops.shade_materials = g_shade_materials;
    ops.shade_fog = g_shade_fog;
    vertex_shade_reset();
    vertex_shade_enable(1);
    static float fog_table[VERTEX_SHADE_FOG_ENTRIES];
    const vertex_shade_fog_params_t fog = { 1.5f, 1.0f, 0x3F800000u, 255.0f };
    for (uint32_t i = 0; i < VERTEX_SHADE_FOG_ENTRIES; i++) fog_table[i] = (float)i / (float)VERTEX_SHADE_FOG_ENTRIES;
    CHECK(vertex_shade_fog_select(fog_table, &fog), "a fog table is taken");
    const uint32_t index = (uint32_t)vertex_shade_material(0x00808080u, 0x00404040u);
    lx_d3d_set_gpu(&ops);
    for (int route = 0; route < 5; route++) {
        const int batching = route != 1, ready = route != 2, tagged = route != 3;
        at = polygon(4, 10, 20, 0.5f, 0);
        for (uint32_t i = 0; i < 4; i++) {
            const uint32_t pair[2] = { f2u(scale), 0x7F000000u | index };
            gp_copy_out(at + i * 32u + 16u, pair, sizeof pair);
        }
        gp_copy_in(words, at, sizeof words);
        memcpy(want, words, sizeof want);
        vertex_shade_expand(want, 1);
        g_shade_ready_value = ready;
        g_shade_count = g_shade_fogs = 0;
        lx_d3d_set_draw_batching(batching);
        com(s_dev, DV_END, 1);
        com(s_dev, DV_BEGIN, 1);
        if (tagged) vertex_shade_tag(at, 4);
        com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
        /* The renderer lost its shaders between the record and the replay. */
        if (route == 4) g_shade_ready_value = 0;
        com(s_dev, DV_END, 1);
        lx_target_flush_draws();
        gp_copy_in(got, at, sizeof got);
        const uint32_t* drawn = (const uint32_t*)G.guest_vertices;
        if (route == 0) {
            CHECK(G.state.shaded && drawn[4] == words[4] && drawn[5] == words[5] && g_shade_count == index + 1u &&
                      g_shade_fogs == 1 && !memcmp(got, words, sizeof got),
                  "a capable renderer gets the words, a shaded state and the materials (shaded %u, %u materials)", G.state.shaded,
                  g_shade_count);
        } else if (route == 3) {
            CHECK(!G.state.shaded && drawn[4] == words[4] && !memcmp(got, words, sizeof got), "an unmarked draw is left alone");
        } else if (route == 4) {
            CHECK(!G.state.shaded && drawn[4] == want[4] && drawn[5] == want[5],
                  "a renderer that stopped computing colours gets them from the recorded copy (%08X %08X)", drawn[4], drawn[5]);
        } else {
            CHECK(!G.state.shaded && drawn[4] == want[4] && drawn[5] == want[5] && got[4] == want[4] && got[5] == want[5],
                  "route %d: computed colours reach the renderer (%08X %08X, wanted %08X %08X)", route, drawn[4], drawn[5], want[4],
                  want[5]);
        }
    }
    vertex_shade_enable(0);
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

/* ---- the ground drawn again over a software polygon ---- */

static unsigned g_terrain_draws, g_terrain_seq;
static jpt_terrain_draw_t g_terrain;
static jpt_render_state_t g_terrain_state;
static int g_terrain_mesh(const jpt_terrain_mesh_t* mesh) { return mesh != NULL; }
static int g_terrain_draw(const jpt_render_state_t* s, const jpt_terrain_draw_t* d) {
    g_terrain_draws++;
    g_terrain_seq = ++G.seq;
    g_terrain = *d;
    g_terrain_state = *s;
    return 1;
}

static void restore_draws(const terrain_fixture_t* f, const jpt_terrain_materials_t* m, jpt_terrain_draw_t* whole,
                          jpt_terrain_draw_t* again) {
    *whole = f->draw;
    whole->materials = m;
    whole->fog_slot = JPT_TERRAIN_NO_FOG;
    *again = *whole;
    again->keep_depth = 1;
    again->depth_scale = 1.0025f;
    again->clip_count = 1;
    again->clip[0][0] = -1.0f;
}

/* As stable_terrain_polygon_drawn draws it: inside the run of the software polygon the game holds locked, after the
 * polygon's spans reach the target and before the spans that follow, with the states of the frame's whole mesh, as
 * lx_d3d_texture_polygon_prepare orders a GPU polygon. */
static void test_terrain_restore(void) {
    static terrain_fixture_t f;
    static tf_material_fan_t m;
    static const uint32_t k_states[] = { RS_ZWRITE, RS_ALPHABLEND, RS_SRCBLEND, RS_DESTBLEND };
    const long box[4] = { 200, 150, 240, 190 };
    const uint32_t at = polygon(4, 10, 20, 0.5f, 0x80FF0000u);
    lx_gpu_ops_t ops = k_guest_ops;
    jpt_terrain_draw_t whole, again;
    jpt_render_state_t whole_state;
    uint32_t saved[4], pitch = 0, va;
    unsigned before;
    tf_init(&f, 0x7E44u);
    tf_material_fan(&m, 4);
    restore_draws(&f, &m.material, &whole, &again);
    for (int i = 0; i < 4; i++) {
        com(s_dev, DV_GETRS, 3, k_states[i], s_out);
        gp_copy_in(&saved[i], s_out, 4);
    }
    ops.shade_fog = g_shade_fog;
    ops.terrain_mesh = g_terrain_mesh;
    ops.terrain_draw = g_terrain_draw;
    lx_d3d_set_gpu(&ops);
    lx_d3d_set_draw_batching(1);
    com(s_dev, DV_END, 1);
    CHECK(!lx_d3d_scene_surface(s_dev, s_back), "outside a scene the target is no scene's");
    com(s_dev, DV_BEGIN, 1);
    CHECK(lx_d3d_scene_surface(s_dev, s_back) && !lx_d3d_scene_surface(s_dev, s_front) && !lx_d3d_scene_surface(s_dev, 0),
          "inside one it is the scene's, and no other surface is");
    CHECK(!lx_d3d_draw_terrain(s_dev, &f.mesh, &again) && !g_terrain_draws, "ground drawn again needs the frame's whole mesh first");

    state(RS_ZWRITE, 1);
    blend(0);
    before = G.guest_draws;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    CHECK(G.guest_draws == before, "a draw before the ground is recorded");
    CHECK(lx_d3d_draw_terrain(s_dev, &f.mesh, &whole) && g_terrain_draws == 1 && G.guest_draws == before + 1 &&
              G.guest_seq < g_terrain_seq,
          "the whole mesh is drawn after the draws recorded before it");
    whole_state = g_terrain_state;
    state(RS_ZWRITE, 0);
    blend(1);
    lx_d3d_cpu_polygon(s_back, box, 0, 0, NULL);
    va = lock(s_back, &pitch);
    CHECK(va != 0, "the software polygon's raster is locked");
    if (!va) return;
    *pixels(va + 160 * pitch + 2 * 210, 2) = 0x07E0;
    G.overlays = 0;
    CHECK(lx_d3d_draw_terrain(s_dev, &f.mesh, &again) && g_terrain_draws == 2 && G.overlays == 1 && G.overlay_seq < g_terrain_seq,
          "drawn again over a software polygon, the polygon's spans reach the target first (%u overlays)", G.overlays);
    CHECK(g_terrain.keep_depth && g_terrain.clip_count == 1 && g_terrain.depth_scale == 1.0025f && whole_state.z_write &&
              !whole_state.alpha_blend && g_terrain_state.z_write == whole_state.z_write &&
              g_terrain_state.alpha_blend == whole_state.alpha_blend,
          "with the whole mesh's states, not the software polygon's");
    lx_d3d_cpu_polygon(s_back, box, 0, 0, NULL); /* the next polygon of the run announces its box before it writes, as raster_lock does */
    *pixels(va + 180 * pitch + 2 * 230, 2) = 0xF800;
    com(s_back, S_UNLOCK, 2, 0u);
    lx_d3d_cpu_polygon_done();
    G.overlays = 0;
    draw();
    lx_target_flush_draws();
    CHECK(G.overlays >= 1 && G.overlay_seq > g_terrain_seq && G.overlay.x <= 230 && G.overlay.x + (int32_t)G.overlay.w > 230 &&
              G.overlay.y <= 180 && G.overlay.y + (int32_t)G.overlay.h > 180,
          "the run goes on after it: spans written later reach the target later (%d,%d %ux%u)", G.overlay.x, G.overlay.y,
          G.overlay.w, G.overlay.h);

    before = g_terrain_draws;
    va = lock(s_back, &pitch);
    CHECK(!lx_d3d_draw_terrain(s_dev, &f.mesh, &again) && g_terrain_draws == before, "a screen another Lock holds refuses it");
    com(s_back, S_UNLOCK, 2, 0u);
    again.materials = NULL;
    CHECK(!lx_d3d_draw_terrain(s_dev, &f.mesh, &again) && g_terrain_draws == before, "so does ground without its materials");
    again.materials = &m.material;
    again.fan = m.fan;
    again.count = 4;
    CHECK(!lx_d3d_draw_terrain(s_dev, &f.mesh, &again) && g_terrain_draws == before, "and a fan instead of the mesh");
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    for (int i = 0; i < 4; i++) state(k_states[i], saved[i]);
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

/* ---- the replay thread: a renderer that notices two threads inside it ---- */

static struct {
    int inside, overlaps, off_thread;
    uint64_t main_thread;
    double draw_ns;
} g_race;

static void busy_ns(double ns) {
    const double until = bench_now_ns() + ns;
    while (bench_now_ns() < until) {}
}

#define ENTER() \
    if (__atomic_fetch_add(&g_race.inside, 1, __ATOMIC_ACQ_REL)) __atomic_add_fetch(&g_race.overlaps, 1, __ATOMIC_RELAXED)
#define LEAVE() __atomic_sub_fetch(&g_race.inside, 1, __ATOMIC_ACQ_REL)

static int r_begin(uint32_t w, uint32_t h) {
    ENTER();
    const int ok = g_begin(w, h);
    LEAVE();
    return ok;
}
static int r_update(uint64_t id, const jpt_render_tex_desc_t* d, const void* p, const jpt_render_rect_t* r) {
    ENTER();
    const int ok = g_update(id, d, p, r);
    LEAVE();
    return ok;
}
static void r_destroy(uint64_t id) {
    ENTER();
    g_destroy(id);
    LEAVE();
}
static int r_draw_guest(const jpt_render_state_t* s, int prim, uint32_t fvf, const void* v, uint32_t n, const uint16_t* ix, uint32_t ixn) {
    ENTER();
    if (jpt_thread_id() != g_race.main_thread) __atomic_add_fetch(&g_race.off_thread, 1, __ATOMIC_RELAXED);
    const int ok = g_draw_guest(s, prim, fvf, v, n, ix, ixn);
    if (g_race.draw_ns > 0) busy_ns(g_race.draw_ns);
    LEAVE();
    return ok;
}
#undef ENTER
#undef LEAVE

/* `draws` polygons that each open a group, flushed every `per_flush`, with `guest_ns` of other work before each one. */
static void replay_frames(const scene_t* s, uint32_t tex_a, unsigned draws, unsigned per_flush, double guest_ns, int write_textures) {
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    for (unsigned i = 0; i < draws; i++) {
        if (guest_ns > 0) busy_ns(guest_ns);
        com(s_dev, DV_SETTEXTURE, 3, 0u, i & 1 ? s->face_b : s->face_a);
        com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->fan, 3u + i % 3u, 0x1Cu);
        if (write_textures && i % per_flush == per_flush - 7u) write_texel(tex_a, 3, 3, (uint16_t)i);
        if (i % per_flush == per_flush - 1u) lx_target_flush_draws();
    }
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
}

static void test_replay_thread(void) {
    enum { DRAWS = 600, PER_FLUSH = 150 };
    scene_t s = { 0 };
    lx_gpu_ops_t ops = k_guest_ops;
    lx_replay_stats_t before, after;
    const uint32_t tex_a = texture(TEXTURE_VIDEO, 64, 64), tex_b = texture(TEXTURE_VIDEO, 32, 32);
    s.face_a = texture_face(tex_a), s.face_b = texture_face(tex_b);
    s.fan = polygon(5, 10, 20, 0.5f, 0x80FF0000u);
    ops.begin = r_begin, ops.texture_update = r_update, ops.texture_destroy = r_destroy, ops.draw_guest = r_draw_guest;
    g_race.main_thread = jpt_thread_id();

    lx_replay_enable(0);
    lx_d3d_set_gpu(&ops);
    CHECK(lx_d3d_gpu() == &ops, "off, the renderer is used as it is");
    lx_d3d_set_draw_batching(1);
    replay_frames(&s, tex_a, DRAWS, PER_FLUSH, 0, 1);
    G.log = 1;
    G.hash = 1469598103934665603ull, G.tris = 0;
    replay_frames(&s, tex_a, DRAWS, PER_FLUSH, 0, 1);
    const uint64_t hash = G.hash;
    const unsigned long long tris = G.tris;
    CHECK(g_race.off_thread == 0, "and every draw is made by the guest's thread");

    lx_replay_enable(1);
    lx_d3d_set_gpu(&ops);
    if (jpt_wp_logical_processors() >= 4) {
        CHECK(lx_replay_real(lx_d3d_gpu()) == &ops, "on, the guest sees a table that waits");
        lx_replay_stats(&before);
        G.hash = 1469598103934665603ull, G.tris = 0;
        const unsigned dead = G.dead_draws;
        replay_frames(&s, tex_a, DRAWS, PER_FLUSH, 3000, 1);
        lx_replay_stats(&after);
        CHECK(G.tris == tris && G.hash == hash, "the same triangles in the same order, state and scissor (%llu and %llu)", tris, G.tris);
        CHECK(after.jobs > before.jobs && g_race.off_thread > 0, "parts of the batches drew on the replay thread (%llu, %d draws)",
              after.jobs - before.jobs, g_race.off_thread);
        CHECK(g_race.overlaps == 0 && G.dead_draws == dead, "never two threads in the renderer, never a dead texture (%d overlaps)",
              g_race.overlaps);
        /* Longer than the spin: the thread has gone to sleep and must wake for the next part. */
        lx_replay_stats(&before);
        for (int i = 0; i < 20; i++) {
            busy_ns(1e6);
            replay_frames(&s, tex_a, PER_FLUSH, PER_FLUSH, 3000, 0);
        }
        lx_replay_stats(&after);
        CHECK(after.jobs >= before.jobs + 20u && g_race.overlaps == 0, "a thread that slept takes the next part (%llu)",
              after.jobs - before.jobs);

        /* Released while its draws may still be running. */
        const uint32_t gone = texture(TEXTURE_VIDEO, 16, 16), gone_face = texture_face(gone);
        scene_t t = s;
        t.face_a = t.face_b = gone_face;
        com(s_dev, DV_END, 1);
        com(s_dev, DV_BEGIN, 1);
        g_race.draw_ns = 20000;
        for (int i = 0; i < 80; i++) {
            com(s_dev, DV_SETTEXTURE, 3, 0u, i & 1 ? t.face_a : s.face_a);
            com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s.fan, 4u, 0x1Cu);
        }
        com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
        com(gone_face, TX_RELEASE, 1);
        com(gone, S_RELEASE, 1);
        com(s_dev, DV_END, 1);
        lx_target_flush_draws();
        g_race.draw_ns = 0;
        CHECK(g_race.overlaps == 0 && G.dead_draws == dead, "a released texture outlives the draws in flight (%d overlaps)",
              g_race.overlaps);
    }
    G.log = 0;

    /* Synthetic: it measures the hand-off against stand-in costs, not the game. */
    double best[2] = { 1e18, 1e18 };
    g_race.draw_ns = 600;
    for (int rep = 0; rep < 5; rep++)
        for (int on = 0; on < 2; on++) {
            lx_replay_enable(on);
            lx_d3d_set_gpu(&ops);
            const double t0 = bench_now_ns();
            replay_frames(&s, tex_a, DRAWS, 75, 4000, 0);
            const double us = (bench_now_ns() - t0) / 1000.0 / (DRAWS / 75);
            if (us < best[on]) best[on] = us;
        }
    printf("linux_d3d_tests: synthetic flush of 75 groups (4 us of guest work and 0.6 us of renderer time each): %.0f us on one "
           "thread, %.0f us with the replay thread\n", best[0], best[1]);
    g_race.draw_ns = 0;

    lx_d3d_set_draw_batching(0);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(s.face_a, TX_RELEASE, 1), com(tex_a, S_RELEASE, 1), com(s.face_b, TX_RELEASE, 1), com(tex_b, S_RELEASE, 1);
    lx_replay_enable(0);
    lx_d3d_set_gpu(&k_ops);
}

/* ---- the replay thread over the real renderers, without a window ---- */

typedef struct {
    const char* name;
    const lx_gpu_ops_t* (*open)(void);
    void (*close)(void);
} real_gpu_t;

static const lx_gpu_ops_t* open_vulkan(void) { return lx_vk_offscreen_gpu(W, H); }
#ifdef _WIN32
static const lx_gpu_ops_t* open_d3d11(void) { return lx_d3d11_offscreen_gpu(W, H, 0); }
static const lx_gpu_ops_t* open_d3d11_render_thread(void) { return lx_d3d11_offscreen_gpu(W, H, 1); }
#endif

typedef struct {
    uint32_t tex[2], face[2], quad[64];
} real_scene_t;

static void fill_texture(uint32_t surface, uint16_t a, uint16_t b) {
    uint32_t pitch = 0, va = lock(surface, &pitch);
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) *pixels(va + y * pitch + x * 2, 2) = ((x ^ y) & 4u) ? a : b;
    com(surface, S_UNLOCK, 2, 0u);
}

static void real_scene_make(real_scene_t* s) {
    s_at = g_scratch + 0x60000;
    for (int i = 0; i < 2; i++) {
        s->tex[i] = texture(TEXTURE_VIDEO, 16, 16);
        s->face[i] = texture_face(s->tex[i]);
        fill_texture(s->tex[i], i ? 0xFF0F : 0xF0F0, 0xFFFF);
    }
    for (int i = 0; i < 64; i++) s->quad[i] = vertices(20.0f + (float)(i % 8) * 62.0f, 30.0f + (float)(i / 8) * 40.0f, 0.5f,
                                                       0xFF000000u | (0x00251709u * (uint32_t)(i + 1)), 0xFF000000u);
}

static void real_scene_release(const real_scene_t* s) {
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    for (int i = 0; i < 2; i++) com(s->face[i], TX_RELEASE, 1), com(s->tex[i], S_RELEASE, 1);
}

/* Every draw opens a group: the textures alternate. */
static void real_draws(const real_scene_t* s, unsigned draws, unsigned per_flush, double guest_ns) {
    for (unsigned i = 0; i < draws; i++) {
        if (guest_ns > 0) busy_ns(guest_ns);
        com(s_dev, DV_SETTEXTURE, 3, 0u, s->face[i & 1]);
        com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->quad[(i * 37u + i / 64u) % 64u], 4u, 0x1Cu);
        if (i % per_flush == per_flush - 1u) lx_target_flush_draws();
    }
}

static uint64_t back_hash(void) {
    uint32_t pitch = 0, va = lock(s_back, &pitch);
    uint64_t h = 1469598103934665603ull;
    unsigned lit = 0;
    if (!va) return 0;
    for (uint32_t y = 0; y < H; y++) {
        const uint16_t* row = pixels(va + y * pitch, W * 2);
        for (uint32_t x = 0; x < W; x++) {
            h = (h ^ row[x]) * 1099511628211ull;
            lit += row[x] != 0;
        }
    }
    com(s_back, S_UNLOCK, 2, 0u);
    return lit > 1000u ? h : 0;
}

/* Draws, texels rewritten between draws that use them, the back buffer read in the middle, a texture released with its
 * draws in flight, and the picture at the end. */
static void real_frame(const real_scene_t* s, uint64_t out[2]) {
    clear_all(0x00000000u);
    com(s_dev, DV_BEGIN, 1);
    real_draws(s, 300, 150, 0);
    fill_texture(s->tex[0], 0x0F0F, 0xF00F);
    real_draws(s, 400, 100000, 300);
    com(s_dev, DV_END, 1);
    out[0] = back_hash();
    com(s_dev, DV_BEGIN, 1);
    const uint32_t gone = texture(TEXTURE_VIDEO, 16, 16), gone_face = texture_face(gone);
    fill_texture(gone, 0xFF00, 0xF0FF);
    for (unsigned i = 0; i < 200; i++) {
        com(s_dev, DV_SETTEXTURE, 3, 0u, i & 1 ? gone_face : s->face[1]);
        com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, s->quad[(i * 11u) % 64u], 4u, 0x1Cu);
    }
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(gone_face, TX_RELEASE, 1);
    com(gone, S_RELEASE, 1);
    real_draws(s, 60, 100000, 0);
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
    out[1] = back_hash();
    fill_texture(s->tex[0], 0xF0F0, 0xFFFF);
}

/* Batched draws, the whole mesh, a software polygon's spans, the ground in front of it drawn again inside its run, and
 * spans written after that. */
static uint64_t restore_frame(const real_scene_t* s, const terrain_fixture_t* f, const jpt_terrain_materials_t* m, int restore,
                              int* drawn) {
    const long box[4] = { 60, 40, 260, 200 };
    jpt_terrain_draw_t whole, again;
    uint32_t pitch = 0, va;
    restore_draws(f, m, &whole, &again);
    clear_all(0x00000000u);
    com(s_dev, DV_BEGIN, 1);
    real_draws(s, 40, 100000, 0);
    *drawn = lx_d3d_draw_terrain(s_dev, &f->mesh, &whole);
    real_draws(s, 20, 100000, 0);
    lx_d3d_cpu_polygon(s_back, box, 0, 0, NULL);
    va = lock(s_back, &pitch);
    for (uint32_t y = 50; va && y < 190; y++)
        for (uint32_t x = 70; x < 250; x++) *pixels(va + y * pitch + 2 * x, 2) = 0x07E0;
    if (restore) *drawn = *drawn && lx_d3d_draw_terrain(s_dev, &f->mesh, &again);
    for (uint32_t y = 120; va && y < 130; y++)
        for (uint32_t x = 70; x < 250; x++) *pixels(va + y * pitch + 2 * x, 2) = 0xF800;
    com(s_back, S_UNLOCK, 2, 0u);
    lx_d3d_cpu_polygon_done();
    real_draws(s, 20, 100000, 0);
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
    return back_hash();
}

/* The same frame drawn directly and recorded, batched and replayed on the replay thread. */
static void test_terrain_restore_real(const char* name, const lx_gpu_ops_t* ops, const real_scene_t* s) {
    static terrain_fixture_t f;
    static tf_material_fan_t m;
    uint64_t without, direct, replayed;
    int drawn[3];
    tf_init(&f, 0x7E45u);
    tf_material_fan(&m, 4);
    lx_d3d_set_draw_batching(0);
    lx_replay_enable(0);
    lx_d3d_set_gpu(ops);
    without = restore_frame(s, &f, &m.material, 0, &drawn[0]);
    direct = restore_frame(s, &f, &m.material, 1, &drawn[1]);
    lx_d3d_set_draw_batching(1);
    lx_replay_enable(1);
    lx_d3d_set_gpu(ops);
    lx_d3d_set_replay_chunk(32);
    replayed = restore_frame(s, &f, &m.material, 1, &drawn[2]);
    lx_d3d_set_replay_chunk(0);
    if (!drawn[0]) {
        printf("linux_d3d_tests: %s draws no terrain mesh here; its ground drawn again is not checked\n", name);
        return;
    }
    CHECK(drawn[1] && drawn[2] && direct && direct != without, "%s: the ground is drawn again over the software polygon", name);
    CHECK(replayed == direct, "%s: recorded, batched and replayed, the same pixels as drawn directly", name);
}

static void real_bench(const real_gpu_t* r, const real_scene_t* s) {
    static const unsigned chunks[] = { 32, 64, 128, 256 }, flush_groups[] = { 75, 600 };
    enum { DRAWS = 600, REPS = 7 };
    const lx_gpu_ops_t* ops = r->open();
    if (!ops) return;
    for (unsigned f = 0; f < 2; f++) {
        double best[5] = { 1e18, 1e18, 1e18, 1e18, 1e18 };
        for (int rep = 0; rep < REPS; rep++)
            for (unsigned mode = 0; mode < 5; mode++) {
                lx_replay_enable(mode ? 1 : 0);
                lx_d3d_set_gpu(ops);
                lx_d3d_set_replay_chunk(mode ? chunks[mode - 1] : 0);
                com(s_dev, DV_BEGIN, 1);
                const double t0 = bench_now_ns();
                real_draws(s, DRAWS, flush_groups[f], 1500);
                lx_target_flush_draws();
                const double us = (bench_now_ns() - t0) / 1000.0;
                com(s_dev, DV_END, 1);
                (void)back_hash();
                if (us < best[mode]) best[mode] = us;
            }
        printf("linux_d3d_tests: %s, %u draws flushed every %u, 1.5 us of guest work each, best of %d: one thread %.0f us; "
               "replay thread with parts of 32 %.0f us, 64 %.0f us, 128 %.0f us, 256 %.0f us\n",
               r->name, (unsigned)DRAWS, flush_groups[f], REPS, best[0], best[1], best[2], best[3], best[4]);
    }
    lx_d3d_set_replay_chunk(0);
    lx_replay_enable(0);
    lx_d3d_set_gpu(&k_ops);
    r->close();
}

/* The back buffer's top-left square after one triangle a pixel, in draws the size of the game's polygons. */
static void shaded_square(uint32_t at, uint32_t side, int tagged, uint16_t* out) {
    uint32_t pitch = 0, va;
    clear_all(0x00000000u);
    com(s_dev, DV_BEGIN, 1);
    for (uint32_t first = 0; first < side * side * 3u; first += 24u) {
        if (tagged) vertex_shade_tag(at + first * 32u, 24u);
        com(s_dev, DV_DRAW, 6, 4u, FVF_TLVERTEX, at + first * 32u, 24u, 0x1Cu);
    }
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
    va = lock(s_back, &pitch);
    if (!va) return;
    for (uint32_t y = 0; y < side; y++) memcpy(out + y * side, pixels(va + y * pitch, side * 2), side * sizeof *out);
    com(s_back, S_UNLOCK, 2, 0u);
}

/* Microseconds from the first of `draws` polygons to the last pixel read back. Nothing is presented here, so all the
 * frames measured must fit the Vulkan renderer's vertex ring together. */
static double shaded_cost(uint32_t at, uint32_t triangles, int tagged, unsigned draws) {
    uint32_t pitch = 0;
    clear_all(0x00000000u);
    const double t0 = bench_now_ns();
    com(s_dev, DV_BEGIN, 1);
    for (unsigned i = 0; i < draws; i++) {
        const uint32_t va = at + (i * 8u % triangles) * 96u;
        if (tagged) vertex_shade_tag(va, 24u);
        com(s_dev, DV_DRAW, 6, 4u, FVF_TLVERTEX, va, 24u, 0x1Cu);
    }
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
    if (lock(s_back, &pitch)) com(s_back, S_UNLOCK, 2, 0u);
    return (bench_now_ns() - t0) / 1000.0;
}

/* Draws left to the vertex shader against the same draws with the original's colours, through the whole draw path. */
static void test_shaded_real(const char* name) {
    enum { SIDE = 48, VERTICES = SIDE * SIDE * 3 };
    static jpt_render_vertex_t shaded[VERTICES], exact[VERTICES];
    static uint16_t want[SIDE * SIDE], got[SIDE * SIDE];
    static const uint32_t k_states[] = { RS_FOGENABLE, RS_FOGCOLOR, RS_SPECULAR };
    uint32_t saved[3], moved;
    s_at = g_scratch + 0x80000;
    const uint32_t at_exact = scratch(sizeof exact), at_shaded = scratch(sizeof shaded);
    for (int i = 0; i < 3; i++) {
        com(s_dev, DV_GETRS, 3, k_states[i], s_out);
        gp_copy_in(&saved[i], s_out, 4);
    }
    vertex_shade_reset();
    vertex_shade_enable(1);
    moved = shade_cases(shaded, exact, SIDE, SIDE);
    CHECK(moved != UINT32_MAX, "the cases encode within one step");
    gp_copy_out(at_exact, exact, sizeof exact);
    state(RS_SPECULAR, 1), state(RS_FOGCOLOR, 0xFFFFFFFFu);
    for (int fog = 0; fog < 2; fog++) {
        vertex_shade_stats_t before, after;
        unsigned lit = 0, different = 0;
        int largest = 0;
        state(RS_FOGENABLE, (uint32_t)fog);
        shaded_square(at_exact, SIDE, 0, want);
        gp_copy_out(at_shaded, shaded, sizeof shaded);
        vertex_shade_stats(&before);
        shaded_square(at_shaded, SIDE, 1, got);
        vertex_shade_stats(&after);
        for (int i = 0; i < SIDE * SIDE; i++) {
            lit += want[i] != 0;
            different += want[i] != got[i];
            for (int shift = 0; shift < 16; shift += shift ? 6 : 5) {
                const int mask = shift == 5 ? 63 : 31, d = abs(((got[i] >> shift) & mask) - ((want[i] >> shift) & mask));
                largest = d > largest ? d : largest;
            }
        }
        printf("linux_d3d_tests: %s, vertices shaded on the GPU, fog %d: %u of %d pixels differ, largest 565 step %d\n", name, fog,
               different, SIDE * SIDE, largest);
        CHECK(after.expanded_vertices == before.expanded_vertices, "%s: the processor did not compute the colours", name);
        CHECK(lit > SIDE * SIDE / 4u, "%s: only %u pixels lit", name, lit);
        CHECK(largest <= fog, "%s, fog %d: %u pixels differ by up to %d", name, fog, different, largest);
    }
    {
        double best[2] = { 1e18, 1e18 };
        for (int rep = 0; rep < 7; rep++)
            for (int on = 0; on < 2; on++) {
                const double us = shaded_cost(on ? at_shaded : at_exact, SIDE * SIDE, on, 1000u);
                if (us < best[on]) best[on] = us;
            }
        printf("linux_d3d_tests: %s, 1000 polygons of 24 vertices to the read back, best of 7: colours in the vertices %.0f us, "
               "computed by the vertex shader %.0f us\n", name, best[0], best[1]);
    }
    vertex_shade_enable(0);
    for (int i = 0; i < 3; i++) state(k_states[i], saved[i]);
}

static void test_replay_real(void) {
    static const real_gpu_t k_real[] = {
#ifdef _WIN32
        { "Direct3D 11", open_d3d11, lx_d3d11_shutdown },
        { "Direct3D 11 with its render thread", open_d3d11_render_thread, lx_d3d11_shutdown },
#endif
        { "Vulkan", open_vulkan, lx_vk_shutdown },
    };
    if (jpt_wp_logical_processors() < 4) return;
    lx_d3d_set_draw_batching(1);
    /* The depth buffer is cleared to 0 here: the draws would all fail the test. */
    com(s_dev, DV_SETRS, 3, (uint32_t)RS_ZENABLE, 0u);
    for (unsigned k = 0; k < sizeof k_real / sizeof k_real[0]; k++) {
        const real_gpu_t* r = &k_real[k];
        uint64_t serial[2] = { 0 }, threaded[2] = { 0 };
        real_scene_t s;
        const lx_gpu_ops_t* ops = r->open();
        if (!ops) {
            printf("linux_d3d_tests: no %s device here; its replay thread checks are skipped\n", r->name);
            continue;
        }
        lx_replay_enable(0);
        lx_d3d_set_gpu(ops);
        test_shaded_real(r->name);
        real_scene_make(&s);
        real_frame(&s, serial);
        real_frame(&s, serial);
        CHECK(serial[0] && serial[1] && serial[0] != serial[1], "%s draws the frame without a window", r->name);
        lx_replay_enable(1);
        lx_d3d_set_gpu(ops);
        for (unsigned c = 0; c < 4; c++) {
            lx_batch_stats_t before, after;
            lx_d3d_batch_stats(&before);
            lx_d3d_set_replay_chunk(32u << c);
            real_frame(&s, threaded);
            lx_d3d_batch_stats(&after);
            CHECK(threaded[0] == serial[0] && threaded[1] == serial[1], "%s, parts of %u groups: the same pixels", r->name, 32u << c);
            CHECK(after.worker_groups > before.worker_groups, "%s, parts of %u groups: the thread drew some", r->name, 32u << c);
        }
        lx_d3d_set_replay_chunk(0);
        test_terrain_restore_real(r->name, ops, &s);
        /* The renderer is replaced while a part is in flight. */
        com(s_dev, DV_BEGIN, 1);
        real_draws(&s, 90, 100000, 0);
        lx_d3d_set_gpu(&k_ops);
        r->close();
        ops = r->open();
        CHECK(ops != NULL, "%s opens again", r->name);
        if (ops) {
            lx_d3d_set_gpu(ops);
            real_draws(&s, 90, 100000, 0);
            com(s_dev, DV_END, 1);
            lx_target_flush_draws();
            real_frame(&s, threaded);
            CHECK(threaded[0] == serial[0] && threaded[1] == serial[1], "%s, created again: the same pixels", r->name);
            /* Closed with a part in flight. */
            com(s_dev, DV_BEGIN, 1);
            real_draws(&s, 90, 100000, 0);
            lx_replay_stop();
            com(s_dev, DV_END, 1);
        }
        real_scene_release(&s);
        lx_d3d_set_gpu(&k_ops);
        r->close();
        real_scene_make(&s);
        real_bench(r, &s);
        real_scene_release(&s);
    }
    com(s_dev, DV_SETRS, 3, (uint32_t)RS_ZENABLE, 1u);
    lx_replay_enable(0);
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

static void test_batched_ordering(void) {
    const uint32_t tex = texture(TEXTURE_VIDEO, 64, 64), face = texture_face(tex), other = texture(TEXTURE_VIDEO, 64, 64),
                   other_face = texture_face(other), at = polygon(4, 10, 20, 0.5f, 0x80FF0000u);
    unsigned draw_seq;
    lx_d3d_stats_t st;
    lx_d3d_set_gpu(&k_guest_ops);
    lx_d3d_set_draw_batching(1);
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, face);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    draw_seq = G.guest_seq;
    write_texel(tex, 3, 3, 0x1234);
    CHECK(G.guest_seq > draw_seq, "a texture written by the guest sees the draws made before it replayed first");
    draw_seq = G.guest_seq;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_target_flush_draws();
    lx_d3d_stats(&st);
    CHECK(G.guest_seq > draw_seq && G.update_seq < G.guest_seq && G.update_seq > draw_seq, "and the draw after it uploads the new texels before it draws");
    draw_seq = G.guest_seq;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_SETTEXTURE, 3, 0u, other_face);
    {
        const unsigned destroys = G.destroys;
        com(face, TX_RELEASE, 1);
        com(tex, S_RELEASE, 1);
        CHECK(G.destroys == destroys && G.guest_seq > draw_seq, "a texture the device let go of is still alive when its recorded draws replay");
    }
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    {
        const unsigned seq = G.guest_seq;
        com(other_face, TX_RELEASE, 1);
        com(other, S_RELEASE, 1);
        CHECK(G.guest_seq > seq && G.dead_draws == 0, "the last texture too, and no draw of the test reached the renderer with a dead texture (%u)",
              G.dead_draws);
    }
    com(s_dev, DV_END, 1);
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

static void test_batched_limits(void) {
    enum { DRAWS = 17000, GROUPS = 700 };
    const uint32_t tex = texture(TEXTURE_VIDEO, 64, 64), face = texture_face(tex), other = texture(TEXTURE_VIDEO, 64, 64),
                   other_face = texture_face(other), at = polygon(4, 10, 20, 0.5f, 0x80FF0000u);
    unsigned long long expected, direct = 0;
    uint64_t direct_hash = 0;
    lx_batch_stats_t a, b;
    lx_d3d_set_gpu(&k_guest_ops);
    G.log = 1;
    for (int pass = 0; pass < 2; pass++) {
        lx_d3d_set_draw_batching(pass);
        lx_d3d_batch_stats(&a);
        com(s_dev, DV_END, 1);
        com(s_dev, DV_BEGIN, 1);
        com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
        G.hash = 1469598103934665603ull;
        G.tris = 0;
        for (int i = 0; i < DRAWS; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
        for (int i = 0; i < GROUPS; i++) {
            com(s_dev, DV_SETTEXTURE, 3, 0u, i & 1 ? other_face : face);
            com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
        }
        com(s_dev, DV_END, 1);
        lx_target_flush_draws();
        if (!pass) direct = G.tris, direct_hash = G.hash;
    }
    lx_d3d_batch_stats(&b);
    CHECK(b.flushes[LX_BATCH_FLUSH_FULL] == a.flushes[LX_BATCH_FLUSH_FULL] && b.buffer_growths > a.buffer_growths &&
              b.buffer_bytes > 3u * (1u << 20),
          "the buffers grow for 700 texture changes and 2.2 MB of vertices instead of replaying them early (%llu growths, %.1f MB)",
          b.buffer_growths - a.buffer_growths, (double)b.buffer_bytes / (1024.0 * 1024.0));
    expected = 2ull * (DRAWS + GROUPS);
    CHECK(direct == expected && G.tris == expected && G.hash == direct_hash,
          "more draws than a group or the buffers hold and more texture changes than groups: every triangle arrives, in order (%llu of %llu)", G.tris, expected);
    G.log = 0;
    lx_d3d_set_draw_batching(0);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(face, TX_RELEASE, 1), com(tex, S_RELEASE, 1), com(other_face, TX_RELEASE, 1), com(other, S_RELEASE, 1);
    lx_d3d_set_gpu(&k_ops);
}

static void test_batched_refusals(void) {
    const uint32_t at = polygon(4, 10, 20, 0.5f, 0x80FF0000u);
    unsigned long long skipped;
    lx_d3d_stats_t st;
    lx_d3d_set_gpu(&k_guest_ops);
    lx_d3d_set_draw_batching(1);
    com(s_dev, DV_END, 1);
    CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu) == SCENE_NOT_IN_SCENE, "a draw outside the scene is refused as before");
    com(s_dev, DV_BEGIN, 1);
    CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, 0x10u, 4u, 0u) == INVALIDPARAMS, "and so is memory that is not there");
    CHECK(com(s_dev, DV_DRAW, 6, FAN, 0x112u, at, 4u, 0u) == INVALIDPARAMS && com(s_dev, DV_DRAW, 6, 9u, FVF_TLVERTEX, at, 4u, 0u) == INVALIDPARAMS,
          "untransformed vertices and unknown primitives too");
    lx_target_flush_draws();
    lx_d3d_stats(&st);
    skipped = st.skipped_draws;
    CHECK(com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 2u, 0x1Cu) == OK, "two vertices draw nothing");
    lx_target_flush_draws();
    lx_d3d_stats(&st);
    CHECK(st.skipped_draws == skipped, "and are not counted as skipped");
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

/* The game's draw (a textured four-vertex fan, the same states) with and without recording: what one draw costs the guest thread
 * on a warm cache, flushes included. */
static void test_batched_cost(void) {
    enum { DRAWS = 20000 };
    const uint32_t tex = texture(TEXTURE_VIDEO, 64, 64), face = texture_face(tex), at = vertices(10, 20, 0.5f, 0x80FF0000u, 0x40112233u);
    double direct = 1e18, batched = 1e18;
    unsigned before;
    const double record_before = perf_section_total_ms(PS_DRAW_RECORD), replay_before = perf_section_total_ms(PS_DRAW_REPLAY);
    lx_d3d_set_gpu(&k_guest_ops);
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, face);
    for (int rep = 0; rep < 3; rep++) {
        double t0, t1;
        lx_d3d_set_draw_batching(0);
        t0 = bench_now_ns();
        for (int i = 0; i < DRAWS; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
        t1 = bench_now_ns();
        if (t1 - t0 < direct) direct = t1 - t0;
        lx_d3d_set_draw_batching(1);
        t0 = bench_now_ns();
        for (int i = 0; i < DRAWS; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
        com(s_dev, DV_END, 1);
        lx_target_flush_draws();
        t1 = bench_now_ns();
        com(s_dev, DV_BEGIN, 1);
        if (t1 - t0 < batched) batched = t1 - t0;
    }
    CHECK(perf_section_total_ms(PS_DRAW_REPLAY) > replay_before && perf_section_total_ms(PS_DRAW_RECORD) > record_before,
          "the record and the replay are charged to their own sections (%.3f and %.3f ms)",
          perf_section_total_ms(PS_DRAW_RECORD) - record_before, perf_section_total_ms(PS_DRAW_REPLAY) - replay_before);
    before = G.guest_draws;
    lx_d3d_set_draw_batching(1);
    for (int i = 0; i < 1000; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
    CHECK(G.guest_draws - before >= 1 && G.guest_draws - before < 1000, "a run of identical draws reaches the renderer in a few calls (%u of 1000)",
          G.guest_draws - before);
    printf("linux_d3d_tests: a draw through the device method %.0f ns direct, %.0f ns recorded and replayed (warm cache, recorder renderer, %d draws)\n",
           direct / DRAWS, batched / DRAWS, DRAWS);
    lx_d3d_set_draw_batching(0);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(face, TX_RELEASE, 1), com(tex, S_RELEASE, 1);
    lx_d3d_set_gpu(&k_ops);
}

static uint64_t probe_call(const uint32_t* a, void* u) {
    (void)a, (void)u;
    return 0;
}

static void test_batched_flush_points(void) {
    const uint32_t keep = ht_register("free", probe_call, 1, HT_CDECL, NULL), other = ht_register("probe_other", probe_call, 0, HT_STDCALL, NULL),
                   at = polygon(4, 10, 20, 0.5f, 0x80FF0000u);
    uint32_t esp = g_stack + 0x8000, eax = 0, edx = 0;
    unsigned before;
    lx_d3d_set_gpu(&k_guest_ops);
    lx_d3d_set_draw_batching(1);
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    before = G.guest_draws;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    gp_write_u32(esp, 0), gp_write_u32(esp + 4, 0);
    CHECK(ht_invoke(keep, &esp, &eax, &edx) && G.guest_draws == before, "a heap call leaves the recorded draws where they are");
    esp = g_stack + 0x8000;
    gp_write_u32(esp, 0);
    CHECK(ht_invoke(other, &esp, &eax, &edx) && G.guest_draws == before + 1, "any other import replays them first");
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    CHECK(G.guest_draws == before + 1 && com(s_dev, DV_GETRS, 3, (uint32_t)RS_ZENABLE, s_out) == OK && G.guest_draws == before + 2,
          "and so does a state read, which is not a state write");
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

/* Lock, Unlock and Load replay the recorded draws only when they use the surface (log 605: _msize and texture Locks cut
 * ~22 batches a frame). */
static void test_batched_surface_dependencies(void) {
    const uint32_t a = texture(TEXTURE_VIDEO, 64, 64), face_a = texture_face(a), b = texture(TEXTURE_VIDEO, 64, 64), face_b = texture_face(b),
                   c = texture(TEXTURE_VIDEO, 64, 64), face_c = texture_face(c), at = polygon(4, 10, 20, 0.5f, 0x80FF0000u),
                   msize = ht_register("_msize", probe_call, 1, HT_CDECL, NULL);
    uint32_t esp = g_stack + 0x8000, eax = 0, edx = 0, pitch = 0;
    unsigned before;
    lx_d3d_set_gpu(&k_guest_ops);
    lx_d3d_set_draw_batching(1);
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, face_a);
    before = G.guest_draws;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    gp_write_u32(esp, 0), gp_write_u32(esp + 4, 0);
    CHECK(ht_invoke(msize, &esp, &eax, &edx) && G.guest_draws == before, "_msize leaves the recorded draws where they are");
    write_texel(b, 1, 1, 0x4321);
    CHECK(G.guest_draws == before, "so does writing a texture none of them uses");
    CHECK(com(face_b, TX_LOAD, 2, face_c) == OK && G.guest_draws == before, "and loading one");
    CHECK(com(face_a, TX_LOAD, 2, face_a) == OK && G.guest_draws == before, "a Load onto itself changes nothing");
    write_texel(a, 2, 2, 0x1234);
    CHECK(G.guest_draws == before + 1, "writing the texture they use replays them first");
    com(s_dev, DV_SETTEXTURE, 3, 0u, face_b);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_target_flush_draws();
    com(s_dev, DV_SETTEXTURE, 3, 0u, face_a);
    before = G.guest_draws;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    write_texel(b, 3, 3, 0x1111);
    CHECK(G.guest_draws == before, "a texture used only by draws already replayed is free again");
    CHECK(lock(s_back, &pitch) != 0 && G.guest_draws == before + 1, "a Lock of the render target replays them");
    com(s_back, S_UNLOCK, 2, 0u);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    CHECK(com(face_a, TX_LOAD, 2, face_a) == OK && com(face_a, TX_LOAD, 2, face_c) == OK && G.guest_draws == before + 2,
          "and so does a Load into the texture they use");
    com(s_dev, DV_END, 1);
    lx_target_flush_draws();
    lx_d3d_set_draw_batching(0);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(face_a, TX_RELEASE, 1), com(a, S_RELEASE, 1), com(face_b, TX_RELEASE, 1), com(b, S_RELEASE, 1), com(face_c, TX_RELEASE, 1),
        com(c, S_RELEASE, 1);
    lx_d3d_set_gpu(&k_ops);
}

/* EndScene keeps a small scene recorded for the next one and replays a large one while it is warm; a draw on another device
 * and render target replays the first device's draws before its own. */
static void test_batched_scenes_and_devices(void) {
    enum { LARGE = 2200 };
    const uint32_t at = polygon(4, 10, 20, 0.5f, 0x80FF0000u), out = scratch(4);
    uint32_t other = 0, other_dev = 0;
    lx_batch_stats_t a, b;
    unsigned before;
    lx_d3d_set_gpu(&k_guest_ops);
    if (com(s_dd4, DD_CREATESURFACE, 4, desc4(0x1007u, 0x2040u, 64, 64, 0, 0x40u, 16, 0xF800, 0x07E0, 0x001F, 0), out, 0u) == OK) other = rd(out);
    if (other && com(s_d3d, D3_CREATEDEVICE, 5, iid_hal(), other, out, 0u) == OK) other_dev = rd(out);
    lx_d3d_set_draw_batching(1);
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    lx_d3d_batch_stats(&a);
    before = G.guest_draws;
    for (int i = 0; i < LARGE; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_END, 1);
    lx_d3d_batch_stats(&b);
    CHECK(b.flushes[LX_BATCH_FLUSH_SCENE] == a.flushes[LX_BATCH_FLUSH_SCENE] + 1 && G.guest_draws > before && b.replayed == a.replayed + LARGE,
          "EndScene replays a scene of more than 256 KB of vertices at once");
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_END, 1);
    lx_d3d_batch_stats(&a);
    CHECK(a.flushes[LX_BATCH_FLUSH_SCENE] == b.flushes[LX_BATCH_FLUSH_SCENE] && a.replayed == b.replayed, "and keeps a small one recorded");
    CHECK(other_dev != 0, "a second device on an offscreen render target");
    if (other_dev) {
        before = G.guest_draws;
        com(other_dev, DV_BEGIN, 1);
        com(other_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
        lx_d3d_batch_stats(&b);
        CHECK(G.guest_draws > before && b.replayed == a.replayed + 1 &&
                  b.flushes[LX_BATCH_FLUSH_DEVICE] + b.flushes[LX_BATCH_FLUSH_SCENE] > a.flushes[LX_BATCH_FLUSH_DEVICE] + a.flushes[LX_BATCH_FLUSH_SCENE],
              "its first draw replays the other device's recorded draw before its own");
        com(other_dev, DV_END, 1);
        lx_target_flush_draws();
        com(other_dev, DV_RELEASE, 1);
    }
    if (other) com(other, S_RELEASE, 1);
    com(s_dev, DV_BEGIN, 1);
    lx_target_flush_draws();
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_ops);
}

/* The game's order (linux_boot.c): the settings choose the renderer, then the boot asks for batching from JPT_DRAW_BATCH
 * alone. Recording follows the renderer of the moment: none yet, chosen later, lost, replaced. */
static void test_batched_production_order(void) {
    const uint32_t tex = texture(TEXTURE_VIDEO, 64, 64), face = texture_face(tex), at = polygon(4, 10, 20, 0.5f, 0x80FF0000u),
                   other = ht_register("probe_batch_flush", probe_call, 0, HT_STDCALL, NULL);
    lx_batch_stats_t a, b;
    uint32_t esp, eax = 0, edx = 0;
    unsigned before;
    int named = 0;
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(NULL);
    lx_d3d_set_draw_batching(1);
    lx_d3d_batch_stats(&a);
    CHECK(a.requested && !a.active && strstr(lx_d3d_draw_batching_state(), "waiting"), "batching asked for before any renderer waits for one (%s)",
          lx_d3d_draw_batching_state());
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_batch_stats(&b);
    CHECK(b.refused[LX_BATCH_REFUSE_RENDERER] == a.refused[LX_BATCH_REFUSE_RENDERER] + 1 && b.recorded == a.recorded,
          "and a draw without one goes the direct way, counted as refused for the renderer");
    lx_d3d_set_gpu(&k_guest_ops);
    lx_d3d_batch_stats(&a);
    CHECK(a.active && strstr(lx_d3d_draw_batching_state(), "recorded"), "the renderer chosen afterwards turns it on (%s)", lx_d3d_draw_batching_state());
    com(s_dev, DV_END, 1);
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_SETTEXTURE, 3, 0u, face);
    before = G.guest_draws;
    for (int i = 0; i < 4; i++) com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_batch_stats(&b);
    CHECK(b.eligible == a.eligible + 4 && b.recorded == a.recorded + 4 && G.guest_draws == before, "four draws are recorded, none drawn yet");
    com(s_dev, DV_END, 1);
    lx_d3d_batch_stats(&a);
    CHECK(G.guest_draws == before && a.replayed == b.replayed && a.flushes[LX_BATCH_FLUSH_IMPORT] == b.flushes[LX_BATCH_FLUSH_IMPORT] &&
              a.flushes[LX_BATCH_FLUSH_SCENE] == b.flushes[LX_BATCH_FLUSH_SCENE],
          "EndScene keeps them recorded");
    com(s_dev, DV_BEGIN, 1);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_batch_stats(&a);
    CHECK(a.scenes_joined == b.scenes_joined + 1 && a.flushes[LX_BATCH_FLUSH_SCENE] == b.flushes[LX_BATCH_FLUSH_SCENE] && G.guest_draws == before,
          "and BeginScene on the same device and target joins the next scene's draw to them");
    esp = g_stack + 0x8000;
    gp_write_u32(esp, 0);
    CHECK(ht_invoke(other, &esp, &eax, &edx), "an import between draws runs");
    lx_d3d_batch_stats(&a);
    for (unsigned i = 0; i < a.top_imports; i++) named |= a.top_import_va[i] == other;
    CHECK(G.guest_draws == before + 1 && a.replayed == b.replayed + 5 && a.groups == b.groups + 1 && a.largest_group >= 5 &&
              a.flushes[LX_BATCH_FLUSH_IMPORT] == b.flushes[LX_BATCH_FLUSH_IMPORT] + 1 && named,
          "the next import that is not a state or draw call replays both scenes as one group, counted under its name");
    b = a;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    ht_batch_flush();
    lx_d3d_batch_stats(&a);
    CHECK(a.flushes[LX_BATCH_FLUSH_RELEASE] == b.flushes[LX_BATCH_FLUSH_RELEASE] + 1, "handing the machine to another guest thread replays first");
    ht_batch_flush();
    lx_d3d_batch_stats(&b);
    CHECK(b.flushes[LX_BATCH_FLUSH_RELEASE] == a.flushes[LX_BATCH_FLUSH_RELEASE], "and nothing pending means no flush");
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    com(s_dev, DV_SETTEXTURE, 3, 0u, face);
    G.generation++;
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_batch_stats(&a);
    CHECK(a.flushes[LX_BATCH_FLUSH_UPLOAD] == b.flushes[LX_BATCH_FLUSH_UPLOAD] + 1 && G.dead_draws == 0,
          "a texture the next draw must upload again replays the draws recorded with the old copy first");
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_set_gpu(NULL);
    lx_d3d_batch_stats(&b);
    CHECK(b.flushes[LX_BATCH_FLUSH_RENDERER] == a.flushes[LX_BATCH_FLUSH_RENDERER] + 1 && !b.active, "a lost renderer replays the pending draws into itself");
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_set_gpu(&k_tl_ops);
    com(s_dev, DV_DRAW, 6, FAN, FVF_TLVERTEX, at, 4u, 0x1Cu);
    lx_d3d_batch_stats(&a);
    CHECK(a.recorded == b.recorded + 1 && a.refused[LX_BATCH_REFUSE_RENDERER] == b.refused[LX_BATCH_REFUSE_RENDERER] + 1 && a.active,
          "the draw in between went straight through, and the renderer that replaced it records again");
    com(s_dev, DV_END, 1);
    lx_d3d_set_draw_batching(0);
    lx_d3d_set_gpu(&k_guest_ops);
    lx_d3d_set_draw_batching(1);
    lx_d3d_batch_stats(&a);
    CHECK(a.active, "asked for after the renderer, it is on at once");
    lx_d3d_set_draw_batching(0);
    lx_d3d_batch_stats(&b);
    CHECK(!b.requested && !b.active && strstr(lx_d3d_draw_batching_state(), "off"), "and JPT_DRAW_BATCH=0 keeps it off");
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    com(face, TX_RELEASE, 1), com(tex, S_RELEASE, 1);
    lx_d3d_set_gpu(&k_ops);
}

static void spin_one_ms(void) {
    const double until = bench_now_ns() + 1e6;
    while (bench_now_ns() < until) {}
}

/* A primitive polygon is timed by how it ended: one that never Locked the screen raster went to a raster in memory. */
static void test_polygon_outcomes(void) {
    gpu_polygon_cost_t cost;
    gpu_polygons_init(1);
    CHECK(gpu_polygons_primitive(GPU_POLYGONS_TEXTURE, spin_one_ms) == 1, "the primitive runs through its session");
    gpu_polygons_cost(GPU_POLYGONS_TEXTURE, &cost);
    CHECK(cost.polygons[GPU_OUTCOME_MEMORY] == 1 && cost.ms[GPU_OUTCOME_MEMORY] >= 0.9 && !cost.polygons[GPU_OUTCOME_GPU] &&
              !cost.polygons[GPU_OUTCOME_CPU_LOCKED] && !cost.polygons[GPU_OUTCOME_DROPPED],
          "a polygon with no screen Lock is a memory raster polygon with its time (%llu, %.3f ms)", cost.polygons[GPU_OUTCOME_MEMORY],
          cost.ms[GPU_OUTCOME_MEMORY]);
    gpu_polygons_cost(GPU_POLYGONS_BUMP, &cost);
    CHECK(!cost.polygons[GPU_OUTCOME_MEMORY], "the other kind has none");
    gpu_polygons_init(0);
    CHECK(gpu_polygons_primitive(GPU_POLYGONS_TEXTURE, spin_one_ms) == 0, "with the path off the caller runs the primitive itself");
    gpu_polygons_cost(GPU_POLYGONS_TEXTURE, &cost);
    CHECK(!cost.polygons[GPU_OUTCOME_MEMORY], "and initialising again starts the counts over");
}

static void test_cleanup(void) {
    lx_d3d_stats_t st;
    com(s_dev, DV_END, 1);
    CHECK(com(s_vp, VP_RELEASE, 1) == 1 && com(s_dev, DV_RELEASE, 1) == 0, "the device releases its viewport and target");
    {
        const uint32_t begin_args[1] = { s_dev }, clear_args[7] = { s_vp, 0, 0, 1, 0, 0, 0 };
        CHECK(call_n(rd(lx_d3d_vtable(LX_D3D_DEVICE3) + 4 * DV_BEGIN), 1, begin_args) == INVALIDPARAMS &&
                  call_n(rd(lx_d3d_vtable(LX_D3D_VIEWPORT3) + 4 * VP_CLEAR2), 7, clear_args) == INVALIDPARAMS,
              "released objects answer nothing");
    }
    lx_target_flush_draws();
    lx_d3d_stats(&st);
    CHECK(st.devices == 0 && st.viewports == 0, "no object is left");
    CHECK(com(s_back, S_DELATTACHED, 3, 0u, s_z) == OK && com(s_z, S_RELEASE, 1) == 0, "the z-buffer detaches");
    com(s_back, S_RELEASE, 1);
    CHECK(com(s_front, S_RELEASE, 1) == 0 && lx_ddraw_surface_count() == 0, "no surface is left (%u)", lx_ddraw_surface_count());
    com(s_d3d, D3_RELEASE, 1);
    com(s_dd4, DD_RELEASE, 1);
    CHECK(com(s_dd, DD_RELEASE, 1) == 0 && lx_ddraw_device_count() == 0, "no DirectDraw object is left");
    CHECK(gp_leak_count() == 0, "no host value was stored in guest memory");
}

static unsigned s_park_destroyed;
static uint64_t s_park_last;
static void park_destroyed(uint64_t id, void* user) {
    (void)user;
    s_park_destroyed++;
    s_park_last = id;
}

static void test_texture_park(void) {
    static tpark_t p;
    tpark_key_t a, b;
    memset(&a, 0, sizeof a);
    a.hash = 0x1234, a.w = 64, a.h = 32, a.format = 1, a.levels = 7;
    CHECK(tpark_budget(0) == TPARK_BUDGET_UNKNOWN && tpark_budget(1ull << 30) == TPARK_BUDGET_FLOOR &&
              tpark_budget(4ull << 30) == ((size_t)256 << 20) && tpark_budget(12ull << 30) == TPARK_BUDGET_CEILING,
          "the park takes a sixteenth of the video memory within 96..512 MB, 256 MB when the driver does not say");
    tpark_init(&p, 1000, 3);
    CHECK(tpark_put(&p, &a, 11, 400, 1.0, park_destroyed, NULL) && p.count == 1 && p.bytes == 400 && s_park_destroyed == 0, "a texture is parked");
    b = a, b.levels = 1;
    CHECK(!tpark_take(&p, &b), "another mip chain is not the same texture");
    b = a, b.palette_sum = 9;
    CHECK(!tpark_take(&p, &b), "nor is another palette");
    b = a, b.keyed = 1;
    CHECK(!tpark_take(&p, &b), "nor a colour key");
    b = a, b.hash ^= 1;
    CHECK(!tpark_take(&p, &b), "nor other pixels");
    CHECK(tpark_take(&p, &a) == 11 && p.count == 0 && p.bytes == 0 && p.adopted == 1, "the same picture takes it back");
    CHECK(!tpark_take(&p, &a), "once");
    tpark_put(&p, &a, 21, 400, 1.0, park_destroyed, NULL);
    b = a, b.hash = 2;
    tpark_put(&p, &b, 22, 400, 2.0, park_destroyed, NULL);
    b.hash = 3;
    tpark_put(&p, &b, 23, 400, 3.0, park_destroyed, NULL);
    CHECK(s_park_destroyed == 1 && s_park_last == 21 && p.count == 2 && p.bytes == 800 && p.evicted == 1, "the budget destroys the oldest first");
    CHECK(!tpark_put(&p, &b, 24, 1001, 4.0, park_destroyed, NULL) && s_park_destroyed == 2 && s_park_last == 24 && p.count == 2,
          "a texture larger than the budget is destroyed");
    tpark_expire(&p, 2.0 + TPARK_MAX_SECONDS + 0.5, park_destroyed, NULL);
    CHECK(s_park_destroyed == 3 && s_park_last == 22 && p.count == 1 && p.expired == 1, "a texture parked for two minutes is destroyed");
    tpark_forget(&p, 4);
    CHECK(p.count == 0 && p.bytes == 0 && p.generation == 4 && s_park_destroyed == 3, "a renderer created again forgets its ids");
    tpark_init(&p, (size_t)1 << 40, 0);
    for (uint64_t i = 1; i <= TPARK_SLOTS + 1; i++) {
        b.hash = i;
        tpark_put(&p, &b, i, 1, (double)i, park_destroyed, NULL);
    }
    CHECK(p.count == TPARK_SLOTS && s_park_last == 1 && s_park_destroyed == 4, "the slots are bounded");
    tpark_drain(&p, park_destroyed, NULL);
    CHECK(p.count == 0 && s_park_destroyed == 4 + TPARK_SLOTS, "and drained");
}

static void test_parked_textures(void) {
    const uint32_t a = texture(TEXTURE_VIDEO, 16, 16), a_t = texture_face(a);
    uint32_t creates, destroys;
    uint64_t first;
    lx_d3d_stats_t st0, st;
    lx_d3d_stats(&st0);
    write_texel(a, 2, 3, 0xF0F0);
    CHECK(com(s_dev, DV_SETTEXTURE, 3, 0u, a_t) == OK, "parking: SetTexture");
    creates = G.creates;
    draw();
    first = G.state.texture_id;
    CHECK(G.creates == creates + 1 && first == G.creates && first < MAX_TEX, "parking: the first draw uploads the texture (%u)", G.creates);
    com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
    destroys = G.destroys;
    com(a_t, TX_RELEASE, 1);
    CHECK(com(a, S_RELEASE, 1) == 0 && G.destroys == destroys && g_alive(first),
          "a freed texture whose GPU copy is its picture is parked, not destroyed");
    {
        const uint32_t b = texture(TEXTURE_VIDEO, 16, 16), b_t = texture_face(b), c = texture(TEXTURE_VIDEO, 16, 16), c_t = texture_face(c);
        const uint32_t d = texture(TEXTURE_VIDEO, 16, 16), d_t = texture_face(d);
        write_texel(b, 2, 3, 0xF0F0);
        com(s_dev, DV_SETTEXTURE, 3, 0u, b_t);
        draw();
        CHECK(G.creates == creates + 1 && G.state.texture_id == first, "a new surface with the same pixels takes it instead of uploading");
        write_texel(c, 2, 3, 0xF0F1);
        com(s_dev, DV_SETTEXTURE, 3, 0u, c_t);
        draw();
        CHECK(G.creates == creates + 2 && G.state.texture_id == G.creates, "other pixels are uploaded");
        lx_d3d_stats(&st);
        CHECK(st.parked_textures - st0.parked_textures == 1 && st.adopted_textures - st0.adopted_textures == 1,
              "parked and adopted textures are counted (%llu, %llu)", st.parked_textures - st0.parked_textures,
              st.adopted_textures - st0.adopted_textures);
        com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
        write_texel(c, 0, 0, 0x1234);
        destroys = G.destroys;
        com(c_t, TX_RELEASE, 1);
        CHECK(com(c, S_RELEASE, 1) == 0 && G.destroys == destroys + 1, "a texture written after its upload is destroyed, not parked");
        com(b_t, TX_RELEASE, 1);
        CHECK(com(b, S_RELEASE, 1) == 0 && G.destroys == destroys + 1 && g_alive(first), "the adopted one is parked again");
        G.generation++;
        memset(G.alive, 0, sizeof G.alive);
        write_texel(d, 2, 3, 0xF0F0);
        com(s_dev, DV_SETTEXTURE, 3, 0u, d_t);
        draw();
        CHECK(G.creates == creates + 3 && G.state.texture_id == G.creates, "a renderer created again adopts nothing it parked before");
        com(s_dev, DV_SETTEXTURE, 3, 0u, 0u);
        com(d_t, TX_RELEASE, 1), com(d, S_RELEASE, 1);
    }
}

int main(void) {
    if (!harness_start()) return 2;
    CHECK(lx_replay_requested(), "the replay thread is asked for without any variable");
    lx_replay_enable(0); /* test_replay_thread and test_replay_real turn it on */
    s_at = g_scratch + 0x1000;
    s_out = scratch(16);
    make_window();
    test_vtables();
    test_essential_slots();
    test_software();
    test_device();
    test_scene_and_draws();
    s_at = g_scratch + 0x20000;
    test_textures();
    test_override();
    test_texture_park();
    test_parked_textures();
    s_at = g_scratch + 0x40000;
    test_many_textures();
    s_at = g_scratch + 0x20000;
    test_water();
    test_sky();
    test_capture_marks();
    test_banded_compare();
    test_banded_capture();
    test_marked_compare_equals_pixels();
    test_marked_compare_cost();
    test_hybrid();
    test_text_dc();
    test_begin_frame_lock();
    test_text_after_text();
    test_gpu_polygon();
    test_polygon_shapes();
    test_polygon_depth();
    test_unpresented_paint();
    test_draw_cost();
    test_batched_equals_direct(&k_guest_ops);
    test_batched_equals_direct(&k_tl_ops);
    test_shaded_draws();
    test_terrain_restore();
    test_replay_thread();
    test_replay_real();
    test_batched_ordering();
    test_batched_limits();
    test_batched_refusals();
    test_batched_flush_points();
    test_batched_surface_dependencies();
    test_batched_scenes_and_devices();
    test_batched_production_order();
    test_batched_cost();
    test_polygon_outcomes();
    test_early_cutout();
    test_cleanup();
    lx_d3d_set_gpu(NULL);
    harness_stop();
    printf("linux_d3d_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
