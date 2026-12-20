/* The Direct3D 11 renderer behind the 64-bit host's GPU operations (d3d11_seam.h), checked by its pixels on a WARP device with
 * an offscreen back buffer: no window, no swap chain, no audio and no game code (renderer_benchmark_d3d11_stubs.c stands in
 * for the host). */
#define COBJMACROS
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <d3d11.h>

#include "ao_policy.h"
#include "ddraw/d3d11_render_thread.h"
#include "ddraw/d3d11_seam.h"
#include "ddraw/d3d_legacy.h"
#include "ddraw/d3d_translate.h"
#include "ddraw/ddraw_compat.h"
#include "ddraw/renderer_backend.h"
#include "ddraw/target_sync.h"
#include "ce_effects.h"
#include "jpt_config.h"
#include "render_host.h"
#include "texture_gpu_policy.h"
#include "near_wall_cases.h"
#include "mesh_gpu_cases.h"
#include "terrain_material_fixture.h"
#include "vertex_shade_cases.h"

extern int g_stub_frames_allowed;

#define LEGACY_W 320u
#define LEGACY_H 240u

/* Direct3D 6 values of the states the draws set. */
#define CMP_ALWAYS 8u
#define CMP_GREATEREQUAL 7u
#define CULL_NONE 1u
#define FILL_SOLID 3u
#define SHADE_GOURAUD 2u
#define BLEND_ZERO 1u
#define BLEND_ONE 2u
#define BLEND_SRCALPHA 5u
#define BLEND_INVSRCALPHA 6u
#define TBLEND_MODULATE 2u
#define TADDRESS_CLAMP 3u
#define TFILTER_POINT 1u
#define TFILTER_LINEAR 2u

#define FOG_BLUE 0xFF0000FFu
#define AO_FOG 0xFFC8D2DCu
#define AO_DARK 0xFF203018u
#define AO_WALL_Z 6.0f
#define AO_WALL_BOTTOM 172.0f
#define AO_FLOOR_Z (1.5f / 0.57735f)

static int g_checks, g_failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        g_checks++;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            g_failures++;                                                                                              \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

/* ---- the presentation the renderer draws to ---- */

static struct {
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    unsigned generation;
    ID3D11Texture2D* back;
    ID3D11RenderTargetView* rtv;
    UINT w, h;
    unsigned long submits;
} P;

static void release_back(void) {
    if (P.rtv) ID3D11RenderTargetView_Release(P.rtv);
    if (P.back) ID3D11Texture2D_Release(P.back);
    P.rtv = NULL;
    P.back = NULL;
    P.w = P.h = 0;
}

static void release_device(void) {
    release_back();
    if (P.ctx) ID3D11DeviceContext_Release(P.ctx);
    if (P.dev) ID3D11Device_Release(P.dev);
    P.ctx = NULL;
    P.dev = NULL;
}

int present_device(ID3D11Device** device, ID3D11DeviceContext** context) {
    if (!P.dev) {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, &level, 1, D3D11_SDK_VERSION, &P.dev, NULL, &P.ctx)))
            return 0;
        P.generation++;
    }
    *device = P.dev;
    *context = P.ctx;
    return 1;
}

unsigned present_device_generation(void) { return P.generation; }

ID3D11RenderTargetView* present_target(HWND window, UINT width, UINT height) {
    D3D11_TEXTURE2D_DESC d;
    (void)window;
    if (P.rtv && P.w == width && P.h == height) return P.rtv;
    release_back();
    memset(&d, 0, sizeof d);
    d.Width = width;
    d.Height = height;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(ID3D11Device_CreateTexture2D(P.dev, &d, NULL, &P.back)) ||
        FAILED(ID3D11Device_CreateRenderTargetView(P.dev, (ID3D11Resource*)P.back, NULL, &P.rtv)))
        return NULL;
    P.w = width;
    P.h = height;
    return P.rtv;
}

int present_submit(int vsync, unsigned generation) {
    (void)vsync;
    (void)generation;
    P.submits++;
    d3d11rt_present(NULL, 0, 0);
    return 1;
}

int present_take_text_layer(void** texture, int* lw, int* lh, int* l, int* t, int* r, int* b) {
    (void)texture; (void)lw; (void)lh; (void)l; (void)t; (void)r; (void)b;
    return 0;
}

void d3d11_present_release(void) {
    d3d11rt_stop();
    if (P.dev) jpt_d3d11_backend_ops.device_lost();
    release_device();
}

void d3d11_present_set_vsync(int on) { (void)on; }
void d3d11_present_set_low_latency(int on) { (void)on; }
void d3d11_present_set_graphics_card(const char* name) { (void)name; }
int d3d11_present_adapter(dd_adapter_t* out) { (void)out; return 0; }
void d3d11_present_frame(HWND window, const BYTE* bits, LONG pitch, const RECT* source, const DDPIXELFORMAT* format,
                         const DDGAMMARAMP* gamma, int gamma_changed, int vsync, unsigned generation) {
    (void)window; (void)bits; (void)pitch; (void)source; (void)format; (void)gamma; (void)gamma_changed; (void)vsync;
    (void)generation;
}
dd_surface_t* dd_surface_from(void* iface) { (void)iface; return NULL; }

static uint32_t* g_back;
static size_t g_back_cap;
static UINT g_back_w, g_back_h;

static int read_back_buffer(void) {
    ID3D11Texture2D* staging = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    int ok = 0;
    if (!P.back) return 0;
    d3d11rt_acquire(JPT_RQ_BARRIER_READBACK);
    ID3D11Texture2D_GetDesc(P.back, &d);
    if (g_back_cap < (size_t)d.Width * d.Height) {
        uint32_t* grown = (uint32_t*)realloc(g_back, (size_t)d.Width * d.Height * 4u);
        if (!grown) return 0;
        g_back = grown;
        g_back_cap = (size_t)d.Width * d.Height;
    }
    g_back_w = d.Width;
    g_back_h = d.Height;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(P.dev, &d, NULL, &staging))) return 0;
    ID3D11DeviceContext_CopyResource(P.ctx, (ID3D11Resource*)staging, (ID3D11Resource*)P.back);
    if (SUCCEEDED(ID3D11DeviceContext_Map(P.ctx, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, &m))) {
        for (UINT y = 0; y < d.Height; y++)
            memcpy(g_back + (size_t)y * d.Width, (const BYTE*)m.pData + (size_t)y * m.RowPitch, (size_t)d.Width * 4u);
        ID3D11DeviceContext_Unmap(P.ctx, (ID3D11Resource*)staging, 0);
        ok = 1;
    }
    ID3D11Texture2D_Release(staging);
    return ok;
}

static uint32_t shown(unsigned x, unsigned y) { return g_back[(size_t)y * g_back_w + x] & 0xFFFFFFu; }
static int channel(uint32_t p, int shift) { return (int)((p >> shift) & 0xFFu); }

static int near888(uint32_t got, unsigned r, unsigned g, unsigned b, int slack) {
    return abs(channel(got, 16) - (int)r) <= slack && abs(channel(got, 8) - (int)g) <= slack && abs(channel(got, 0) - (int)b) <= slack;
}

/* ---- the host's side of the seam ---- */

static uint16_t g_scene[640 * 480];

static int start(unsigned box_w, unsigned box_h, unsigned msaa, int filter, int ao, int threaded) {
    jpt_win_renderer_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.requested = JPT_RENDERER_D3D11;
    cfg.box_w = box_w;
    cfg.box_h = box_h;
    cfg.filter = filter;
    cfg.msaa = msaa;
    cfg.ao_level = ao;
    cfg.water_refraction = 1;
    cfg.enhanced_sky = 1;
    cfg.threaded = threaded;
    cfg.frame_queue = threaded ? 1u : 0u;
    g_stub_frames_allowed = 1;
    return d3d11_seam_start(&cfg);
}

static jpt_render_tex_desc_t texture_desc(uint32_t w, uint32_t h, int standalone) {
    jpt_render_tex_desc_t d;
    memset(&d, 0, sizeof d);
    d.width = w;
    d.height = h;
    d.pitch = w * 4u;
    d.format = JPT_TEXFMT_BGRA8888_PREPARED;
    d.standalone = standalone;
    d.mip_levels = 1;
    return d;
}

static uint64_t solid_texture(uint32_t w, uint32_t h, uint32_t bgra, int standalone, int alpha) {
    jpt_render_tex_desc_t d = texture_desc(w, h, standalone);
    uint32_t texels[16 * 16];
    d.has_alpha = alpha;
    for (uint32_t i = 0; i < w * h; i++) texels[i] = bgra;
    return d3d11_seam_texture_create(&d, texels);
}

static jpt_render_state_t flat_state(void) {
    jpt_render_state_t st;
    memset(&st, 0, sizeof st);
    st.z_func = CMP_ALWAYS;
    st.src_blend = BLEND_ONE;
    st.dst_blend = BLEND_ZERO;
    st.shade_mode = SHADE_GOURAUD;
    st.cull_mode = CULL_NONE;
    st.fill_mode = FILL_SOLID;
    st.tex_map_blend = TBLEND_MODULATE;
    st.tex_addr_u = st.tex_addr_v = TADDRESS_CLAMP;
    st.tex_min_filter = st.tex_mag_filter = TFILTER_POINT;
    return st;
}

/* Two triangles over a rectangle in render target pixels, uv 0..1, one depth value. */
static void quad(jpt_render_vertex_t v[6], float left, float top, float right, float bottom, uint32_t diffuse) {
    const float xs[6] = { left, right, left, right, right, left }, ys[6] = { top, top, bottom, top, bottom, bottom };
    for (int i = 0; i < 6; i++) {
        memset(&v[i], 0, sizeof v[i]);
        v[i].sx = xs[i];
        v[i].sy = ys[i];
        v[i].sz = 0.5f;
        v[i].rhw = 1.0f;
        v[i].diffuse = diffuse;
        v[i].specular = 0xFF000000u;
        v[i].tu = xs[i] == left ? 0.0f : 1.0f;
        v[i].tv = ys[i] == top ? 0.0f : 1.0f;
    }
}

static void draw_quad(const jpt_render_state_t* st, float l, float t, float r, float b, uint32_t diffuse) {
    jpt_render_vertex_t v[6];
    quad(v, l, t, r, b, diffuse);
    CHECK(d3d11_seam_draw(st, JPT_PRIM_TRIANGLELIST, v, 6, NULL, 0), "a draw failed");
}

static int open_frame(uint32_t legacy_w, uint32_t legacy_h, uint32_t clear) {
    uint32_t w = 0, h = 0;
    if (!d3d11_seam_begin(legacy_w, legacy_h)) return 0;
    d3d11_seam_target_size(&w, &h);
    d3d11_seam_scissor(0, 0, 0, w, h);
    d3d11_seam_clear(1, clear, 1, 0.0f);
    return 1;
}

static int present_full(uint32_t width, uint32_t height, const uint8_t* overlay, int ow, int oh) {
    d3d11_seam_present_t p;
    memset(&p, 0, sizeof p);
    p.window = (HWND)(UINT_PTR)1;
    p.width = width;
    p.height = height;
    p.view[2] = p.view[3] = 1.0f;
    p.overlay = overlay;
    p.overlay_w = ow;
    p.overlay_h = oh;
    return d3d11_seam_present_scene(&p) && read_back_buffer();
}

static int read_all(uint32_t w, uint32_t h) {
    const jpt_render_rect_t all = { 0, 0, w, h };
    return d3d11_seam_read_scene(&all, w, h, g_scene, w);
}

/* RGB565 near a colour: each channel within two steps of its five or six bits. */
static int near565(uint16_t got, unsigned r, unsigned g, unsigned b) {
    const int dr = (int)(got >> 11) - (int)(r >> 3), dg = (int)((got >> 5) & 63u) - (int)(g >> 2), db = (int)(got & 31u) - (int)(b >> 3);
    return dr >= -2 && dr <= 2 && dg >= -2 && dg <= 2 && db >= -2 && db <= 2;
}

static uint16_t at(unsigned x, unsigned y, unsigned w) { return g_scene[y * w + x]; }

/* ---- tests ---- */

static void test_before_start(void) {
    CHECK(!d3d11_seam_active(), "the seam is active before it started");
    CHECK(!d3d11_seam_begin(LEGACY_W, LEGACY_H), "a frame opened before the seam started");
    CHECK(!d3d11_seam_texture_alive(((uint64_t)1 << 32) | 1u), "a handle is alive before the seam started");
}

static void test_texture_validation(uint64_t* green) {
    static const uint32_t texels[4] = { 0xFF00FF00u, 0xFF00FF00u, 0xFF00FF00u, 0xFF00FF00u };
    const jpt_render_tex_desc_t good = texture_desc(2, 2, 1);
    const jpt_render_rect_t dirty = { 1, 1, 1, 1 };
    jpt_render_tex_desc_t bad;
    uint64_t id;

    bad = good;
    bad.format = JPT_TEXFMT_RGB565;
    CHECK(!d3d11_seam_texture_create(&bad, texels), "an unconverted format was accepted");
    bad = good;
    bad.pitch = 12;
    CHECK(!d3d11_seam_texture_create(&bad, texels), "padded rows were accepted");
    bad = good;
    bad.width = 8193;
    CHECK(!d3d11_seam_texture_create(&bad, texels), "a texture beyond 8192 texels a side was accepted");
    bad = good;
    bad.mip_levels = 5;
    CHECK(!d3d11_seam_texture_create(&bad, texels), "more levels than a 2x2 chain has were accepted");
    CHECK(!d3d11_seam_texture_create(&good, NULL), "a texture without pixels was accepted");

    id = d3d11_seam_texture_create(&good, texels);
    CHECK(id != 0, "a valid texture was refused");
    CHECK(d3d11_seam_texture_alive(id), "a new texture is not alive");
    CHECK(!d3d11_seam_texture_alive(id ^ ((uint64_t)1 << 32)), "a handle of another epoch is alive");
    CHECK(!d3d11_seam_texture_alive(id + 1000u), "a handle past the table is alive");
    CHECK(d3d11_seam_texture_update(id, &good, texels, NULL), "a whole update failed");
    CHECK(d3d11_seam_texture_update(id, &good, texels, &dirty), "a partial update failed");
    *green = id;
}

static void test_frame(uint64_t green) {
    const jpt_render_rect_t mark = { 100, 100, 8, 8 }, outside = { LEGACY_W - 4, 0, 8, 8 };
    static uint32_t white[8 * 8];
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t v[6];
    uint32_t w = 0, h = 0;
    uint16_t last[4];
    int ok = 1;

    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFF0000u), "no frame opened");
    d3d11_seam_target_size(&w, &h);
    CHECK(w == 640 && h == 480, "target %ux%u, expected the 640x480 render box", w, h);
    CHECK(!d3d11_seam_read_last(last, 2, 2, 2), "a last frame exists before any present");
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read");
    for (unsigned i = 0; i < LEGACY_W * LEGACY_H && ok; i++) ok = near565(g_scene[i], 255, 0, 0);
    CHECK(ok, "the clear did not fill the target with red");

    draw_quad(&st, 0.0f, 0.0f, (float)w / 2.0f, (float)h, 0xFF0000FFu);
    st.has_texture = 1;
    st.texture_id = green;
    draw_quad(&st, (float)w / 2.0f, (float)h / 2.0f, (float)w, (float)h, 0xFFFFFFFFu);
    st.texture_id = green + 1000u;
    quad(v, 0.0f, 0.0f, 8.0f, 8.0f, 0xFFFFFFFFu);
    CHECK(!d3d11_seam_draw(&st, JPT_PRIM_TRIANGLELIST, v, 6, NULL, 0), "a draw with a dead texture was accepted");
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read after the draws");
    CHECK(near565(at(40, 120, LEGACY_W), 0, 0, 255), "left half %04X, expected blue", at(40, 120, LEGACY_W));
    CHECK(near565(at(280, 40, LEGACY_W), 255, 0, 0), "top right %04X, expected the red clear", at(280, 40, LEGACY_W));
    CHECK(near565(at(280, 200, LEGACY_W), 0, 255, 0), "bottom right %04X, expected the green texture", at(280, 200, LEGACY_W));

    d3d11_seam_scissor(1, 0, 0, 64, 48);
    d3d11_seam_clear(1, 0xFFFFFFFFu, 0, 0.0f);
    d3d11_seam_scissor(0, 0, 0, w, h);
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read after the scissored clear");
    CHECK(near565(at(10, 10, LEGACY_W), 255, 255, 255), "inside the scissor %04X, expected white", at(10, 10, LEGACY_W));
    CHECK(near565(at(40, 120, LEGACY_W), 0, 0, 255), "outside the scissor %04X, expected blue", at(40, 120, LEGACY_W));

    for (unsigned i = 0; i < 8 * 8; i++) white[i] = 0xFFFFFFFFu;
    CHECK(d3d11_seam_overlay(white, 8, &mark, LEGACY_W, LEGACY_H, 1), "an opaque overlay failed");
    CHECK(!d3d11_seam_overlay(white, 8, &outside, LEGACY_W, LEGACY_H, 1), "an overlay past the screen was accepted");
    CHECK(!d3d11_seam_overlay(white, 4, &mark, LEGACY_W, LEGACY_H, 1), "an overlay with a short pitch was accepted");
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read after the overlay");
    CHECK(near565(at(103, 103, LEGACY_W), 255, 255, 255), "overlay %04X, expected white", at(103, 103, LEGACY_W));
    CHECK(near565(at(120, 120, LEGACY_W), 0, 0, 255), "beside the overlay %04X, expected blue", at(120, 120, LEGACY_W));
    CHECK(!d3d11_seam_read_scene(&mark, 640, 480, g_scene, LEGACY_W), "a readback of another screen size was accepted");
    CHECK(present_full(640, 480, NULL, 0, 0), "the scene was not presented");
    CHECK(near888(shown(80, 240), 0, 0, 255, 2), "presented left %06X, expected blue", shown(80, 240));
    CHECK(near888(shown(560, 400), 0, 255, 0, 2), "presented bottom right %06X, expected green", shown(560, 400));
    CHECK(d3d11_seam_read_last(g_scene, LEGACY_W, LEGACY_H, LEGACY_W), "the last frame could not be read");
    CHECK(near565(at(40, 120, LEGACY_W), 0, 0, 255), "last frame %04X, expected blue", at(40, 120, LEGACY_W));
}

/* Letterbox bars, the premultiplied overlay in the picture's view, and CPU pictures. */
static void test_presentation(void) {
    static uint32_t overlay[64 * 48];
    static const uint16_t green565[4] = { 0x07E0, 0x07E0, 0x07E0, 0x07E0 };
    static const uint32_t xrgb[4] = { 0x00FF8000u, 0x00FF8000u, 0x00FF8000u, 0x00FF8000u };
    d3d11_seam_present_t p;
    memset(&p, 0, sizeof p);
    p.window = (HWND)(UINT_PTR)1;
    p.width = 320;
    p.height = 240;
    p.view[0] = 0.25f;
    p.view[2] = 0.75f;
    p.view[3] = 1.0f;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(d3d11_seam_present_scene(&p) && read_back_buffer(), "a letterboxed present failed");
    CHECK(near888(shown(10, 120), 0, 0, 0, 0), "left bar %06X, expected black", shown(10, 120));
    CHECK(near888(shown(310, 120), 0, 0, 0, 0), "right bar %06X, expected black", shown(310, 120));
    CHECK(near888(shown(160, 120), 255, 255, 255, 2), "view %06X, expected white", shown(160, 120));

    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) {
            overlay[y * 64 + x] = 0xFF0000FFu;       /* opaque red, premultiplied RGBA */
            overlay[y * 64 + 32 + x] = 0x80008000u;  /* half green */
        }
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(present_full(64, 48, (const uint8_t*)overlay, 64, 48), "an overlay present failed");
    CHECK(near888(shown(4, 4), 255, 0, 0, 2), "opaque overlay %06X, expected red", shown(4, 4));
    CHECK(near888(shown(36, 4), 127, 255, 127, 3), "blended overlay %06X, expected light green", shown(36, 4));
    CHECK(near888(shown(20, 30), 255, 255, 255, 2), "no overlay %06X, expected white", shown(20, 30));

    p.view[0] = 0.25f;
    p.view[2] = 0.75f;
    p.overlay = (const uint8_t*)overlay;
    p.overlay_w = 64;
    p.overlay_h = 48;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(d3d11_seam_present_scene(&p) && read_back_buffer(), "a letterboxed overlay present failed");
    CHECK(near888(shown(4, 4), 0, 0, 0, 0), "overlay in the left bar %06X, expected black", shown(4, 4));
    CHECK(near888(shown(310, 4), 0, 0, 0, 0), "overlay in the right bar %06X, expected black", shown(310, 4));
    CHECK(near888(shown(84, 4), 255, 0, 0, 2), "overlay at the view's corner %06X, expected red", shown(84, 4));
    CHECK(near888(shown(164, 4), 127, 255, 127, 3), "blended overlay in the view %06X, expected light green", shown(164, 4));
    p.overlay = NULL;

    p.view[0] = 0.0f;
    p.view[2] = 1.0f;
    CHECK(d3d11_seam_present_picture(&p, green565, 2, 2, 4, 1) && read_back_buffer(), "an RGB565 picture failed");
    CHECK(near888(shown(160, 120), 0, 255, 0, 2), "RGB565 picture %06X, expected green", shown(160, 120));
    CHECK(d3d11_seam_present_picture(&p, xrgb, 2, 2, 8, 0) && read_back_buffer(), "an XRGB picture failed");
    CHECK(near888(shown(160, 120), 255, 128, 0, 2), "XRGB picture %06X, expected orange", shown(160, 120));
    CHECK(!d3d11_seam_present_picture(&p, xrgb, 2, 2, 4, 0), "a short pitch was accepted");
}

static void test_fog_and_sky(uint64_t white) {
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t v[6];
    static const float sky[5] = { 0.5f, 0.5f, 0.5f, 0.0f, 0.5f };
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    st.fog_enable = 1;
    st.fog_color = FOG_BLUE;
    quad(v, 0.0f, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFF0000u);
    for (int i = 0; i < 6; i++) v[i].specular = 0x80000000u;
    CHECK(d3d11_seam_draw(&st, JPT_PRIM_TRIANGLELIST, v, 6, NULL, 0), "a fogged draw failed");
    CHECK(read_all(LEGACY_W, LEGACY_H) && near565(at(160, 120, LEGACY_W), 128, 0, 127),
          "half fog %04X, expected red mixed with blue", at(160, 120, LEGACY_W));

    st.has_texture = 1;
    st.texture_id = white;
    d3d11_seam_sky_params(sky);
    st.sky_mode = 1;
    draw_quad(&st, 0.0f, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFFFFFFu);
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read");
    CHECK(near565(at(160, 120, LEGACY_W), 255, 255, 255), "sky toward the camera %04X, expected white", at(160, 120, LEGACY_W));
    CHECK(near565(at(3, 3, LEGACY_W), 0, 0, 255), "sky at the horizon %04X, expected fog", at(3, 3, LEGACY_W));
    st.sky_mode = 0;
    draw_quad(&st, 0.0f, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFFFFFFu);
    CHECK(read_all(LEGACY_W, LEGACY_H) && near565(at(3, 3, LEGACY_W), 255, 255, 255),
          "after the sky %04X, expected the vertex fog again (none)", at(3, 3, LEGACY_W));
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
}

/* Repeated states are skipped on the device; a state set again after another must take effect again. */
static void test_state_changes(void) {
    jpt_render_state_t flat = flat_state(), added = flat_state();
    const float half = (float)LEGACY_W / 2.0f;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    added.alpha_blend = 1;
    added.dst_blend = BLEND_ONE;
    draw_quad(&flat, 0.0f, 0.0f, half, (float)LEGACY_H, 0xFF0000FFu);
    draw_quad(&added, 0.0f, 0.0f, half, (float)LEGACY_H, 0xFF00FF00u);
    draw_quad(&added, 0.0f, 0.0f, half, (float)LEGACY_H, 0xFFFF0000u);
    draw_quad(&flat, half, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFF0000u);
    draw_quad(&flat, half, (float)LEGACY_H / 2.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFF00FF00u);
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read");
    CHECK(near565(at(40, 120, LEGACY_W), 255, 255, 255), "two additive draws over blue %04X, expected white", at(40, 120, LEGACY_W));
    CHECK(near565(at(280, 40, LEGACY_W), 255, 0, 0), "opaque after additive %04X, expected red", at(280, 40, LEGACY_W));
    CHECK(near565(at(280, 200, LEGACY_W), 0, 255, 0), "a second opaque draw %04X, expected green", at(280, 200, LEGACY_W));
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
}

/* The game's draw: one textured four-vertex fan of guest D3DTLVERTEX per call, the same states run after run. */
static void test_draw_cost(uint64_t texture) {
    enum { DRAWS = 20000, FAN = 6, TLVERTEX = 0x1C4 };
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t v[6];
    LARGE_INTEGER f, t0, t1;
    int ok = 1;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    quad(v, 10.0f, 10.0f, 20.0f, 20.0f, 0xFFFFFFFFu);
    v[3] = v[5];
    st.has_texture = 1;
    st.texture_id = texture;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < DRAWS; i++) ok &= d3d11_seam_draw_guest(&st, FAN, TLVERTEX, v, 4, NULL, 0);
    QueryPerformanceCounter(&t1);
    CHECK(ok, "a draw of the run failed");
    printf("d3d11_seam_tests: guest-vertex fan draw %.0f ns per call (%d draws, WARP)\n",
           (double)(t1.QuadPart - t0.QuadPart) * 1e9 / (double)f.QuadPart / DRAWS, DRAWS);
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
}

/* The cost of a draw after other code has used the caches: every draw preceded by a pass over `bytes` of other memory, against the
 * same draws replayed in runs of eight after one pass (what recording draws and replaying them together does), and eight
 * draws as one indexed call. The cost of the passes themselves is measured alone and taken off. */
static double thrash(volatile unsigned char* buf, size_t bytes) {
    unsigned sum = 0;
    for (size_t i = 0; i < bytes; i += 64) {
        buf[i]++;
        sum += buf[i];
    }
    return (double)sum;
}

static double now_ns(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e9 / (double)f.QuadPart;
}

static void test_cold_draw_cost(uint64_t texture) {
    enum { DRAWS = 4000, FAN = 6, LIST = 4, TLVERTEX = 0x1C4, RUN = 8 };
    static const size_t sizes[] = { 0, 64u << 10, 512u << 10, 4u << 20 };
    static jpt_render_vertex_t v[4];
    static jpt_render_vertex_t merged[4 * RUN];
    static uint16_t indices[6 * RUN];
    volatile unsigned char* buf = (volatile unsigned char*)calloc(1, 4u << 20);
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t quad_v[6];
    double stamp = 1e18, a, b;
    int ok = 1;
    CHECK(buf != NULL, "no memory for the cache test");
    if (!buf) return;
    quad(quad_v, 10.0f, 10.0f, 20.0f, 20.0f, 0xFFFFFFFFu);
    quad_v[3] = quad_v[5];
    memcpy(v, quad_v, sizeof v);
    for (int k = 0; k < RUN; k++) {
        memcpy(merged + 4 * k, v, sizeof v);
        indices[6 * k + 0] = (uint16_t)(4 * k), indices[6 * k + 1] = (uint16_t)(4 * k + 1), indices[6 * k + 2] = (uint16_t)(4 * k + 2);
        indices[6 * k + 3] = (uint16_t)(4 * k), indices[6 * k + 4] = (uint16_t)(4 * k + 2), indices[6 * k + 5] = (uint16_t)(4 * k + 3);
    }
    st.has_texture = 1;
    st.texture_id = texture;
    for (int i = 0; i < 1000; i++) {
        a = now_ns();
        b = now_ns();
        if (b - a < stamp) stamp = b - a;
    }
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        double each = 1e18, runs = 1e18, one = 1e18;
        for (int rep = 0; rep < 3; rep++) {
            double sum = 0;
            for (int i = 0; i < DRAWS; i++) {
                thrash(buf, sizes[s]);
                a = now_ns();
                ok &= d3d11_seam_draw_guest(&st, FAN, TLVERTEX, v, 4, NULL, 0);
                b = now_ns();
                sum += b - a - stamp;
            }
            if (sum < each) each = sum;
            sum = 0;
            for (int i = 0; i < DRAWS / RUN; i++) {
                thrash(buf, sizes[s]);
                a = now_ns();
                for (int k = 0; k < RUN; k++) ok &= d3d11_seam_draw_guest(&st, FAN, TLVERTEX, v, 4, NULL, 0);
                b = now_ns();
                sum += b - a - stamp;
            }
            if (sum < runs) runs = sum;
            sum = 0;
            for (int i = 0; i < DRAWS / RUN; i++) {
                thrash(buf, sizes[s]);
                a = now_ns();
                ok &= d3d11_seam_draw_guest(&st, LIST, TLVERTEX, merged, 4 * RUN, indices, 6 * RUN);
                b = now_ns();
                sum += b - a - stamp;
            }
            if (sum < one) one = sum;
        }
        printf("d3d11_seam_tests: after %4zu KB of other memory, per draw: one call each %.0f ns, runs of %d calls %.0f ns, one indexed call per run "
               "%.0f ns (WARP, %.0f ns per timestamp taken off)\n",
               sizes[s] >> 10, each / DRAWS, RUN, runs / DRAWS, one / DRAWS, stamp);
    }
    CHECK(ok, "a draw of the cache test failed");
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
    free((void*)buf);
}

/* Vertical stripes behind a half transparent water surface; a constant wave slope shifts them. */
static void water_frame(uint64_t stripes_texture, uint64_t grey, const float* waves) {
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t v[6];
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    st.has_texture = 1;
    st.texture_id = stripes_texture;
    for (unsigned x = 0; x < LEGACY_W; x += 32) draw_quad(&st, (float)x, 0.0f, (float)x + 16.0f, (float)LEGACY_H, 0xFFFFFFFFu);
    d3d11_seam_select_waves(0);
    d3d11_seam_water_params(waves, 4, 4);
    st.texture_id = grey;
    st.water_mode = 1;
    st.alpha_blend = 1;
    st.src_blend = BLEND_SRCALPHA;
    st.dst_blend = BLEND_INVSRCALPHA;
    quad(v, 0.0f, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFFFFFFu);
    for (int i = 0; i < 6; i++) v[i].rhw = FX_WATER_RHW_METRE;
    CHECK(d3d11_seam_draw(&st, JPT_PRIM_TRIANGLELIST, v, 6, NULL, 0), "a water draw failed");
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the water frame was not presented");
}

static void test_water(void) {
    static float flat_waves[4 * 4 * 2], slope[4 * 4 * 2];
    const uint64_t stripes_texture = solid_texture(4, 4, 0xFFFFFFFFu, 1, 0), grey = solid_texture(4, 4, 0x80808080u, 1, 1);
    uint32_t flat_pixel, moved_pixel;
    for (int i = 0; i < 4 * 4; i++) slope[i * 2] = 0.1f;
    water_frame(stripes_texture, grey, flat_waves);
    flat_pixel = shown(12, 120);
    CHECK(channel(flat_pixel, 8) > channel(shown(20, 120), 8) + 60, "flat water keeps the stripes (%06X, %06X)", flat_pixel,
          shown(20, 120));
    water_frame(stripes_texture, grey, slope);
    moved_pixel = shown(12, 120);
    CHECK(channel(flat_pixel, 8) > channel(moved_pixel, 8) + 60, "waves did not refract: %06X still, %06X moving", flat_pixel,
          moved_pixel);
    d3d11_seam_texture_destroy(stripes_texture);
    d3d11_seam_texture_destroy(grey);
}

/* A wall meeting a floor, vertices stored as the game stores them (depth and rhw 0.1 / metres). */
static void room_quad(float y0, float y1, float z_top, float z_bottom, uint32_t visibility) {
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t v[6];
    quad(v, 0.0f, y0, (float)LEGACY_W, y1, AO_DARK);
    for (int i = 0; i < 6; i++) {
        const float z = v[i].sy == y0 ? z_top : z_bottom;
        v[i].sz = v[i].rhw = 0.1f / z;
        v[i].specular = visibility << 24;
    }
    st.z_enable = 1;
    st.z_write = 1;
    st.z_func = CMP_GREATEREQUAL;
    st.fog_enable = 1;
    st.fog_color = AO_FOG;
    CHECK(d3d11_seam_draw(&st, JPT_PRIM_TRIANGLELIST, v, 6, NULL, 0), "a room draw failed");
}

static int g_crease[2][LEGACY_W * 12];

/* The second frame at a level: a level applies only to a frame drawn wholly with it. */
static int room_frame(int level, int gameplay, uint32_t visibility, int slot) {
    for (int pass = 0; pass < 2; pass++) {
        if (!open_frame(LEGACY_W, LEGACY_H, AO_FOG)) return 0;
        d3d11_seam_ao_params(level, gameplay);
        room_quad(0.0f, AO_WALL_BOTTOM, AO_WALL_Z, AO_WALL_Z, visibility);
        room_quad(AO_WALL_BOTTOM, (float)LEGACY_H, AO_WALL_Z, AO_FLOOR_Z, visibility);
        if (!present_full(LEGACY_W, LEGACY_H, NULL, 0, 0)) return 0;
    }
    for (int y = 0; y < 12; y++)
        for (int x = 0; x < (int)LEGACY_W; x++) g_crease[slot][y * LEGACY_W + x] = channel(shown((unsigned)x, (unsigned)AO_WALL_BOTTOM - 6u + (unsigned)y), 8);
    return 1;
}

static int crease_darkening(void) {
    int worst = 0;
    for (int y = 0; y < 12; y++)
        for (int x = (int)LEGACY_W / 3; x < (int)LEGACY_W * 2 / 3; x++) {
            const int d = g_crease[0][y * LEGACY_W + x] - g_crease[1][y * LEGACY_W + x];
            if (d > worst) worst = d;
        }
    return worst;
}

static void test_ambient_occlusion(void) {
    CHECK(room_frame(JPT_AO_OFF, 1, 255, 0) && room_frame(JPT_AO_HIGH, 1, 255, 1), "the AO frames were not presented");
    CHECK(crease_darkening() >= 4, "ASSAO darkened the corner by %d", crease_darkening());
    CHECK(room_frame(JPT_AO_HIGH, 0, 255, 1), "a menu frame was not presented");
    CHECK(crease_darkening() == 0, "ASSAO ran outside gameplay (%d)", crease_darkening());
    CHECK(room_frame(JPT_AO_OFF, 1, 0, 0) && room_frame(JPT_AO_HIGH, 1, 0, 1), "the fogged frames were not presented");
    CHECK(crease_darkening() == 0, "ASSAO darkened full fog (%d)", crease_darkening());
}

static uint64_t g_many[1500];

static void test_resource_lifetime(void) {
    const jpt_render_tex_desc_t tiny = texture_desc(4, 4, 0), wide = texture_desc(8, 8, 0);
    static uint32_t texels[8 * 8];
    jpt_render_state_t st = flat_state();
    const jpt_render_rect_t corner = { 0, 0, 2, 2 };
    unsigned alive = 0, dead = 0;
    for (int i = 0; i < 64; i++) texels[i] = 0xFF0000FFu;
    for (unsigned i = 0; i < 1500; i++) g_many[i] = d3d11_seam_texture_create(&tiny, texels);
    for (unsigned i = 0; i < 1500; i += 2) d3d11_seam_texture_destroy(g_many[i]);
    for (unsigned i = 0; i < 1500; i++) {
        if (d3d11_seam_texture_alive(g_many[i])) alive++;
        else dead++;
    }
    CHECK(alive == 750 && dead == 750, "%u alive and %u dead of 1500 after destroying every other one", alive, dead);
    for (unsigned i = 0; i < 1500; i += 2) g_many[i] = d3d11_seam_texture_create(&tiny, texels);
    CHECK(d3d11_seam_texture_alive(g_many[1498]), "a texture in a reused slot is not alive");

    for (int i = 0; i < 64; i++) texels[i] = 0xFFFF0000u;
    CHECK(d3d11_seam_texture_update(g_many[3], &wide, texels, NULL), "an update to a new size failed");
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    st.has_texture = 1;
    st.texture_id = g_many[3];
    draw_quad(&st, 0.0f, 0.0f, (float)LEGACY_W / 2, (float)LEGACY_H, 0xFFFFFFFFu);
    for (int i = 0; i < 64; i++) texels[i] = 0xFF00FF00u;
    CHECK(d3d11_seam_texture_update(g_many[5], &tiny, texels, &corner), "a partial update failed");
    st.texture_id = g_many[5];
    draw_quad(&st, (float)LEGACY_W / 2, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFFFFFFu);
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read");
    CHECK(near565(at(40, 40, LEGACY_W), 255, 0, 0), "resized texture %04X, expected red", at(40, 40, LEGACY_W));
    CHECK(near565(at(180, 20, LEGACY_W), 0, 255, 0), "updated corner %04X, expected green", at(180, 20, LEGACY_W));
    CHECK(near565(at(300, 220, LEGACY_W), 0, 0, 255), "untouched texels %04X, expected blue", at(300, 220, LEGACY_W));
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
    for (unsigned i = 0; i < 1500; i++) d3d11_seam_texture_destroy(g_many[i]);
}

static void test_device_loss(void) {
    const unsigned before = d3d11_seam_generation();
    const uint64_t old = solid_texture(4, 4, 0xFF00FF00u, 1, 0);
    jpt_render_state_t st = flat_state();
    uint64_t made;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    jpt_d3d11_backend_ops.device_lost();
    release_device();
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened on a new device");
    CHECK(d3d11_seam_generation() != before, "the generation did not change with the device");
    CHECK(!d3d11_seam_texture_alive(old), "a texture of the lost device is alive");
    made = solid_texture(4, 4, 0xFF00FF00u, 1, 0);
    st.has_texture = 1;
    st.texture_id = made;
    draw_quad(&st, 0.0f, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFFFFFFu);
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the new device did not present");
    CHECK(near888(shown(160, 120), 0, 255, 0, 2), "after the device change %06X, expected green", shown(160, 120));
    d3d11_seam_texture_destroy(made);
}

/* Black and white halves of a triangle's edge: only multisampling mixes them. */
static unsigned mixed_edge_pixels(unsigned msaa) {
    jpt_render_state_t st = flat_state();
    jpt_render_vertex_t v[3];
    unsigned mixed = 0;
    memset(v, 0, sizeof v);
    v[0].sx = 0.0f, v[0].sy = 0.0f;
    v[1].sx = (float)LEGACY_W, v[1].sy = 37.0f;
    v[2].sx = 0.0f, v[2].sy = (float)LEGACY_H;
    for (int i = 0; i < 3; i++) v[i].sz = 0.5f, v[i].rhw = 1.0f, v[i].diffuse = 0xFFFFFFFFu, v[i].specular = 0xFF000000u;
    CHECK(start(LEGACY_W, LEGACY_H, msaa, D3DR_FILTER_POINT, JPT_AO_OFF, 0), "the seam did not start");
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    CHECK(d3d11_seam_draw(&st, JPT_PRIM_TRIANGLELIST, v, 3, NULL, 0), "the triangle failed");
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the triangle was not presented");
    for (unsigned y = 0; y < LEGACY_H; y++)
        for (unsigned x = 0; x < LEGACY_W; x++) {
            const int g = channel(shown(x, y), 8);
            if (g > 20 && g < 235) mixed++;
        }
    d3d11_seam_stop();
    return mixed;
}

static void test_msaa(void) {
    const unsigned single = mixed_edge_pixels(1), multi = mixed_edge_pixels(4);
    CHECK(single == 0, "%u mixed pixels without multisampling", single);
    CHECK(multi > 40, "%u mixed pixels with 4x multisampling", multi);
}

/* A 2x2 black and white checker over the whole screen. */
static unsigned grey_pixels(int filter, uint32_t state_filter) {
    static const uint32_t checker[4] = { 0xFF000000u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFF000000u };
    const jpt_render_tex_desc_t d = texture_desc(2, 2, 1);
    jpt_render_state_t st = flat_state();
    unsigned greys = 0;
    CHECK(start(LEGACY_W, LEGACY_H, 1, filter, JPT_AO_OFF, 0), "the seam did not start");
    st.has_texture = 1;
    st.texture_id = d3d11_seam_texture_create(&d, checker);
    st.tex_min_filter = st.tex_mag_filter = state_filter;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
    draw_quad(&st, 0.0f, 0.0f, (float)LEGACY_W, (float)LEGACY_H, 0xFFFFFFFFu);
    CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the checker was not presented");
    for (unsigned y = 0; y < LEGACY_H; y++)
        for (unsigned x = 0; x < LEGACY_W; x++) {
            const int g = channel(shown(x, y), 8);
            if (g > 40 && g < 215) greys++;
        }
    d3d11_seam_stop();
    return greys;
}

/* video_hd.c's frames on the 64-bit host: the Smacker codes through video_gpu.c's passes over the whole window, the picture
 * laid out by vl_layout, the subtitle at the window's size over it, and black before the first frame. */
static void test_video(void) {
    enum { VW = 64, VH = 48 };
    static uint16_t codes[VW * VH];
    static uint32_t subtitle[8 * 4];
    video_gpu_frame_t f;
    vl_layout_t layout;
    d3d11_seam_subtitle_t sub;
    d3d11_seam_present_t p;
    unsigned lit = 0;
    for (int i = 0; i < VW * VH; i++) codes[i] = 0x07E0;
    for (int i = 0; i < 8 * 4; i++) subtitle[i] = 0xFFFFFFFFu;
    memset(&f, 0, sizeof f);
    f.rows = (const uint8_t*)codes;
    f.stride = VW * 2;
    f.width = VW;
    f.policy = vl_policy_for(0, VH);
    f.rgb565 = 1;
    f.smooth = f.deblock = 1;
    memset(&p, 0, sizeof p);
    p.window = (HWND)(UINT_PTR)1;
    p.width = 320;
    p.height = 180;
    p.view[2] = p.view[3] = 1.0f;
    layout = vl_layout(320, 180, VW, VH);
    CHECK(layout.video.w == 240 && layout.video.h == 180 && layout.video.x == 40, "a 4:3 video in 320x180 is 240x180 at x=40 (%d,%d %dx%d)",
          layout.video.x, layout.video.y, layout.video.w, layout.video.h);
    CHECK(d3d11_seam_present_video(&p, NULL, NULL, NULL) && read_back_buffer(), "a black video frame failed");
    CHECK(g_back_w == 320 && g_back_h == 180, "the video is drawn at the window's size (%ux%u)", g_back_w, g_back_h);
    CHECK(near888(shown(160, 90), 0, 0, 0, 0), "before the first frame the window is black (%06X)", shown(160, 90));
    CHECK(d3d11_seam_present_video(&p, &f, &layout, NULL) && read_back_buffer(), "a video frame failed");
    CHECK(near888(shown(160, 90), 0, 255, 0, 8), "the picture's centre %06X, expected the codes' green", shown(160, 90));
    CHECK(near888(shown(42, 2), 0, 255, 0, 12) && near888(shown(277, 177), 0, 255, 0, 12),
          "the picture fills its 240x180 rect (%06X, %06X)", shown(42, 2), shown(277, 177));
    for (unsigned x = 0; x < 40; x++) lit += channel(shown(x, 90), 8) > 0;
    CHECK(lit > 0, "the sides are extended from the picture, not left as bars (%u lit pixels)", lit);
    sub.pixels = subtitle;
    sub.x = 100, sub.y = 150, sub.w = 8, sub.h = 4;
    sub.generation = 1;
    CHECK(d3d11_seam_present_video(&p, &f, &layout, &sub) && read_back_buffer(), "a video frame with a subtitle failed");
    CHECK(near888(shown(103, 151), 255, 255, 255, 2), "the subtitle is over the picture at its window pixels (%06X)", shown(103, 151));
    CHECK(near888(shown(160, 90), 0, 255, 0, 8), "and the picture around it is unchanged (%06X)", shown(160, 90));
    CHECK(!d3d11_seam_present_video(&p, &f, NULL, NULL), "a frame without its layout was accepted");
    {
        /* The step falls between texels 33 and 34; columns 166 and 168 sit 7/30 and 23/30 of the way across, where the
         * clamped Catmull-Rom of the final pass differs from linear scaling and never leaves the two levels. */
        int low, high, darkest = 255, brightest = 0, rise, fall;
        for (int i = 0; i < VW * VH; i++) codes[i] = i % VW < 34 ? 0x4208 : 0xBDF7;
        CHECK(d3d11_seam_present_video(&p, &f, &layout, NULL) && read_back_buffer(), "a frame with a vertical edge failed");
        low = channel(shown(50, 90), 8), high = channel(shown(270, 90), 8);
        for (unsigned x = 130; x < 210; x++) {
            const int g = channel(shown(x, 90), 8);
            darkest = g < darkest ? g : darkest;
            brightest = g > brightest ? g : brightest;
        }
        rise = channel(shown(166, 90), 8) - low, fall = high - channel(shown(168, 90), 8);
        CHECK(high - low > 100 && darkest + 1 >= low && brightest <= high + 1, "the upscaled edge has no halo (%d..%d in %d..%d)",
              darkest, brightest, low, high);
        CHECK(abs(rise * 1000 - (high - low) * 186) <= 2000 && abs(fall * 1000 - (high - low) * 186) <= 2000,
              "the picture on screen is upscaled with Catmull-Rom (levels %d and %d, steps %d and %d)", low, high, rise, fall);
        for (int i = 0; i < VW * VH; i++) codes[i] = 0x07E0;
    }

    p.width = 400;
    p.height = 200;
    layout = vl_layout(400, 200, VW, VH);
    CHECK(d3d11_seam_present_video(&p, &f, &layout, NULL) && read_back_buffer(), "a frame after the window grew failed");
    CHECK(g_back_w == 400 && g_back_h == 200, "the next frame is drawn at the window's new size (%ux%u)", g_back_w, g_back_h);
    CHECK(layout.video.x == 66 && layout.video.w == 267, "laid out again: 267x200 at x=66 (%dx%d at %d)", layout.video.w,
          layout.video.h, layout.video.x);
    CHECK(near888(shown(69, 2), 0, 255, 0, 12) && near888(shown(331, 197), 0, 255, 0, 12) && near888(shown(200, 100), 0, 255, 0, 8),
          "the picture fills its new rect (%06X, %06X, %06X)", shown(69, 2), shown(331, 197), shown(200, 100));
}

static float g_panel_colour[4];
static int g_panel_w, g_panel_h, g_panel_calls;

static int fill_panel(void* device, void* context, void* target, int width, int height) {
    (void)device;
    g_panel_w = width, g_panel_h = height;
    g_panel_calls++;
    ID3D11DeviceContext_ClearRenderTargetView((ID3D11DeviceContext*)context, (ID3D11RenderTargetView*)target, g_panel_colour);
    return 1;
}

/* Over a GPU scene: the loading screen's and HD menus' layer (premultiplied BGRA at the view's pixels, only its changed rows
 * uploaded) fills the picture's view, and the HUD and menus Dear ImGui draws on the renderer's device come over it at the
 * view's own pixels; the bars stay black. */
static void test_scene_layers(void) {
    enum { FW = 160, FH = 240 };
    static uint32_t layer[FW * FH];
    d3d11_seam_present_t p;
    g_panel_calls = 0;
    for (unsigned i = 0; i < FW * FH; i++) layer[i] = i < FW * FH / 2 ? 0xFF0000FFu : 0u; /* opaque blue over the top half */
    memset(&p, 0, sizeof p);
    p.window = (HWND)(UINT_PTR)1;
    p.width = 320;
    p.height = 240;
    p.view[0] = 0.25f;
    p.view[2] = 0.75f;
    p.view[3] = 1.0f;
    p.frontend = layer;
    p.frontend_w = FW;
    p.frontend_h = FH;
    p.frontend_dirty[2] = FW;
    p.frontend_dirty[3] = FH;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(d3d11_seam_present_scene(&p) && read_back_buffer(), "a scene with the HD layer failed");
    CHECK(near888(shown(81, 1), 0, 0, 255, 2) && near888(shown(238, 118), 0, 0, 255, 2),
          "the layer covers the view from its corner (%06X, %06X)", shown(81, 1), shown(238, 118));
    CHECK(near888(shown(160, 200), 255, 255, 255, 2), "its clear half shows the scene (%06X)", shown(160, 200));
    CHECK(near888(shown(78, 60), 0, 0, 0, 0) && near888(shown(242, 60), 0, 0, 0, 0), "the bars stay black (%06X, %06X)",
          shown(78, 60), shown(242, 60));

    for (unsigned i = 0; i < FW * 8; i++) layer[i] = 0xFFFF0000u;
    for (unsigned i = FW * 60; i < FW * 70; i++) layer[i] = 0xFF00FF00u;
    p.frontend_dirty[3] = 8;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(d3d11_seam_present_scene(&p) && read_back_buffer(), "a scene with a changed band failed");
    CHECK(near888(shown(160, 4), 255, 0, 0, 2), "the changed band is uploaded (%06X)", shown(160, 4));
    CHECK(near888(shown(160, 65), 0, 0, 255, 2), "rows outside the changed rectangle are not uploaded again (%06X)", shown(160, 65));

    g_panel_colour[0] = 0.0f, g_panel_colour[1] = 0.5f, g_panel_colour[2] = 0.0f, g_panel_colour[3] = 0.5f;
    p.draw_panel = fill_panel;
    p.frontend_dirty[0] = p.frontend_dirty[1] = p.frontend_dirty[2] = p.frontend_dirty[3] = 0;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(d3d11_seam_present_scene(&p) && read_back_buffer(), "a scene with the GPU panel failed");
    CHECK(g_panel_calls == 1 && g_panel_w == 160 && g_panel_h == 240, "the panel is drawn once at the view's pixels (%dx%d)",
          g_panel_w, g_panel_h);
    CHECK(near888(shown(160, 200), 127, 255, 127, 3), "half green over the scene (%06X)", shown(160, 200));
    CHECK(near888(shown(160, 100), 0, 127, 127, 3), "and over the HD layer (%06X)", shown(160, 100));
    CHECK(near888(shown(40, 100), 0, 0, 0, 0), "never in the bars (%06X)", shown(40, 100));

    p.draw_panel = NULL;
    p.frontend = NULL;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFFFFFFFFu), "no frame opened");
    CHECK(d3d11_seam_present_scene(&p) && read_back_buffer(), "a plain scene failed");
    CHECK(near888(shown(160, 100), 255, 255, 255, 2), "without them the scene alone is shown (%06X)", shown(160, 100));
}

static void polygon_box(gpu_texture_polygon_t* p, float l, float t, float r, float b) {
    memset(p, 0, sizeof *p);
    p->count = 4;
    p->x[0] = l, p->y[0] = t, p->x[1] = r, p->y[1] = t, p->x[2] = r, p->y[2] = b, p->x[3] = l, p->y[3] = b;
    p->plane[2][0] = 1.0f;
    p->plane[3][0] = l, p->plane[3][1] = t;
    p->clamped = 1;
    p->umax = p->vmax = 7.0f;
    p->line = 8;
    p->umask = p->tile_mask = 0xFFFFFFFFu;
}

/* The perspective-textured and bump software primitives drawn by the GPU (gpu_polygons.c): texels through the CLUT, u
 * across the polygon from its plane, the bump texel through its intensity table, at the render box's scale. */
static void test_texture_polygon(void) {
    static uint8_t texels[64];
    static uint16_t clut[TGPU_CLUT_ENTRIES], bump_texels[64], bump_clut[TGPU_CLUT_ENTRIES];
    static uint8_t table[TGPU_BUMP_TABLE_BYTES];
    gpu_texture_polygon_t p;
    for (unsigned i = 0; i < 64; i++) texels[i] = (uint8_t)(i & 7u);
    clut[0] = 0x001F, clut[7] = 0xF800;
    for (unsigned i = 1; i < 7; i++) clut[i] = 0xFFFF;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened for the polygons");
    polygon_box(&p, 40.0f, 40.0f, 120.0f, 100.0f);
    p.plane[0][1] = 0.1f;
    p.texels = texels, p.texel_bytes = sizeof texels;
    p.clut = clut, p.clut_entries = TGPU_CLUT_ENTRIES;
    CHECK(!d3d11_seam_texture_polygon(&p), "a polygon was drawn without its preparation");
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_READY, "the textured polygon was refused");
    CHECK(d3d11_seam_texture_polygon(&p), "the textured polygon was not drawn");
    CHECK(!d3d11_seam_texture_polygon(&p), "a preparation drew twice");

    polygon_box(&p, 160.0f, 40.0f, 240.0f, 100.0f);
    p.kind = GPU_POLYGON_BUMP;
    bump_texels[0] = 0x0C05; /* row 3 of the CLUT, angle 5 */
    for (unsigned i = 1; i < 64; i++) bump_texels[i] = bump_texels[0];
    table[0] = 1;
    bump_clut[1u * 64u + 3u] = 0x07E0;
    p.texels = (const uint8_t*)bump_texels, p.texel_bytes = sizeof bump_texels;
    p.bump_table = table, p.light_theta = 0x0C05;
    p.clut = bump_clut, p.clut_entries = tgpu_bump_clut_entries(table);
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_READY && d3d11_seam_texture_polygon(&p), "the bump polygon was not drawn");
    p.origin_bytes = 4;
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_NO_RESOURCES, "a polygon outside the surface's pixels was taken");

    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read after the polygons");
    CHECK(near565(at(45, 70, LEGACY_W), 0, 0, 255), "left of the polygon %04X, expected texel 0 (blue)", at(45, 70, LEGACY_W));
    CHECK(near565(at(115, 70, LEGACY_W), 255, 0, 0), "right of the polygon %04X, expected texel 7 (red)", at(115, 70, LEGACY_W));
    CHECK(near565(at(80, 70, LEGACY_W), 255, 255, 255), "middle of the polygon %04X, expected texel 4 (white)", at(80, 70, LEGACY_W));
    CHECK(near565(at(30, 70, LEGACY_W), 0, 0, 0) && near565(at(80, 110, LEGACY_W), 0, 0, 0), "the polygon spilled past its edges");
    CHECK(near565(at(200, 70, LEGACY_W), 0, 255, 0), "bump polygon %04X, expected green", at(200, 70, LEGACY_W));
    CHECK(near565(at(250, 70, LEGACY_W), 0, 0, 0), "the bump polygon spilled past its edge");
}

/* The Gouraud-lit primitive: the texel through the CLUT row its trapezoid's plane gives the pixel, a ramp across one
 * trapezoid and two trapezoids side by side over the same rows (two triangles of a fan). */
static void test_gouraud_polygon(void) {
    static uint8_t texels[64];
    static uint16_t clut[4u * TGPU_CLUT_ENTRIES];
    static const uint16_t colours[4] = { 0x001F, 0x07E0, 0xF800, 0xFFFF };
    gpu_texture_polygon_t p;
    for (unsigned i = 0; i < 64; i++) texels[i] = 3;
    for (unsigned r = 0; r < 4; r++) clut[r * TGPU_CLUT_ENTRIES + 3u] = colours[r];
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened for the Gouraud polygons");
    polygon_box(&p, 40.0f, 130.0f, 120.0f, 190.0f);
    p.kind = GPU_POLYGON_GOURAUD;
    p.texels = texels, p.texel_bytes = sizeof texels;
    p.clut = clut, p.clut_entries = TGPU_CLUT_ENTRIES;
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_READY, "the Gouraud polygon was refused");
    p.clut_entries = 4u * TGPU_CLUT_ENTRIES;
    p.shades = 1;
    p.shade[0][0][0] = 0.0f, p.shade[0][0][1] = 59.0f, p.shade[0][0][2] = 0.0f, p.shade[0][0][3] = 0.0f;
    p.shade[0][1][0] = p.shade[0][1][1] = 80.0f;
    p.shade[0][2][0] = 0.5f, p.shade[0][2][1] = 0.05f;
    CHECK(d3d11_seam_texture_polygon(&p), "the Gouraud polygon was not drawn");

    polygon_box(&p, 160.0f, 130.0f, 240.0f, 190.0f);
    p.kind = GPU_POLYGON_GOURAUD;
    p.texels = texels, p.texel_bytes = sizeof texels;
    p.clut = clut, p.clut_entries = TGPU_CLUT_ENTRIES;
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_READY, "the fan polygon was refused");
    p.clut_entries = 4u * TGPU_CLUT_ENTRIES;
    p.shades = 2;
    p.shade[0][0][1] = p.shade[1][0][1] = 59.0f;
    p.shade[0][1][0] = p.shade[0][1][1] = 40.0f;
    p.shade[0][2][0] = 1.0f;
    p.shade[1][0][2] = p.shade[1][0][3] = 40.0f;
    p.shade[1][1][0] = p.shade[1][1][1] = 80.0f;
    p.shade[1][2][0] = 3.0f;
    CHECK(d3d11_seam_texture_polygon(&p), "the fan polygon was not drawn");
    p.shades = 0;
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_READY && !d3d11_seam_texture_polygon(&p),
          "a Gouraud polygon without trapezoids was drawn");

    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read after the Gouraud polygons");
    CHECK(near565(at(45, 160, LEGACY_W), 0, 0, 255), "row 0 at the ramp's start %04X", at(45, 160, LEGACY_W));
    CHECK(near565(at(55, 160, LEGACY_W), 0, 255, 0), "row 1 at x 15 %04X", at(55, 160, LEGACY_W));
    CHECK(near565(at(75, 160, LEGACY_W), 255, 0, 0), "row 2 at x 35 %04X", at(75, 160, LEGACY_W));
    CHECK(near565(at(115, 160, LEGACY_W), 255, 255, 255), "the last row clamps the ramp's end %04X", at(115, 160, LEGACY_W));
    CHECK(near565(at(170, 160, LEGACY_W), 0, 255, 0), "the left trapezoid's row %04X", at(170, 160, LEGACY_W));
    CHECK(near565(at(230, 160, LEGACY_W), 255, 255, 255), "the right trapezoid's row %04X", at(230, 160, LEGACY_W));
    CHECK(near565(at(130, 160, LEGACY_W), 0, 0, 0), "the Gouraud polygon spilled past its edge");
}

/* A white polygon of 40 by 20 whose depth runs from left to right. */
static void deep_polygon(uint32_t kind, float l, float t, int tested, float left, float right) {
    static uint8_t texels[64], table[TGPU_BUMP_TABLE_BYTES];
    static uint16_t clut[TGPU_CLUT_ENTRIES], bump_texels[64];
    gpu_texture_polygon_t p;
    for (unsigned i = 0; i < TGPU_CLUT_ENTRIES; i++) clut[i] = 0xFFFF;
    polygon_box(&p, l, t, l + 40.0f, t + 20.0f);
    p.kind = kind;
    p.texels = texels, p.texel_bytes = sizeof texels;
    p.clut = clut, p.clut_entries = TGPU_CLUT_ENTRIES;
    if (kind == GPU_POLYGON_BUMP) {
        p.texels = (const uint8_t*)bump_texels, p.texel_bytes = sizeof bump_texels;
        p.bump_table = table;
        p.clut_entries = tgpu_bump_clut_entries(table);
    } else if (kind == GPU_POLYGON_GOURAUD) {
        p.shades = 1;
        p.shade[0][0][1] = 19.0f;
        p.shade[0][1][0] = p.shade[0][1][1] = 40.0f;
    }
    p.depth_test = tested;
    p.depth[0] = p.depth[3] = left;
    p.depth[1] = p.depth[2] = right;
    CHECK(d3d11_seam_texture_polygon_prepare(&p) == GPU_POLYGON_READY && d3d11_seam_texture_polygon(&p), "polygon of kind %u was not drawn", kind);
}

/* Software polygons against the scene's depth, as GPU polygons of each kind and as a box of CPU pixels: a blue wall at
 * depth 0.5 covers the left half of the screen, nothing the right one. */
static void test_polygon_depth(void) {
    enum { BOX_W = 60, BOX_H = 20 };
    static uint32_t packed[BOX_W * BOX_H];
    const jpt_render_rect_t wall_box = { 20, 160, BOX_W, BOX_H }, open_box = { 200, 160, BOX_W, BOX_H };
    const uint16_t codes[3] = { tsync_depth_code(0.25f), tsync_depth_code(0.75f), TSYNC_DEPTH_PASS };
    jpt_render_state_t st = flat_state();
    uint32_t w = 0, h = 0;
    st.z_enable = st.z_write = 1;
    st.z_func = CMP_GREATEREQUAL;
    for (unsigned y = 0; y < BOX_H; y++)
        for (unsigned x = 0; x < BOX_W; x++) packed[y * BOX_W + x] = y < 4 ? 0u : (uint32_t)codes[x / 20u] << 16 | 0xF800u;
    CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened for the depth of polygons");
    d3d11_seam_target_size(&w, &h);
    draw_quad(&st, 0.0f, 0.0f, (float)w / 2.0f, (float)h, 0xFF0000FFu);
    for (uint32_t kind = GPU_POLYGON_TEXTURE; kind <= GPU_POLYGON_GOURAUD; kind++) {
        const float top = 20.0f + 40.0f * (float)kind;
        deep_polygon(kind, 20.0f, top, 1, 0.25f, 0.75f);
        deep_polygon(kind, 80.0f, top, 0, 0.25f, 0.25f);
        deep_polygon(kind, 200.0f, top, 1, 0.25f, 0.25f);
    }
    deep_polygon(GPU_POLYGON_TEXTURE, 20.0f, 130.0f, 1, 0.1f, 4.0f);
    CHECK(d3d11_seam_overlay_depth(packed, BOX_W, &wall_box, LEGACY_W, LEGACY_H) &&
              d3d11_seam_overlay_depth(packed, BOX_W, &open_box, LEGACY_W, LEGACY_H),
          "a box of pixels with depth was refused");
    CHECK(!d3d11_seam_overlay_depth(packed, BOX_W - 1, &wall_box, LEGACY_W, LEGACY_H), "a short pitch was accepted");
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read after the polygons with depth");
    for (uint32_t kind = GPU_POLYGON_TEXTURE; kind <= GPU_POLYGON_GOURAUD; kind++) {
        const unsigned y = 30u + 40u * kind;
        CHECK(near565(at(30, y, LEGACY_W), 0, 0, 255), "kind %u shows through the wall (%04X)", kind, at(30, y, LEGACY_W));
        CHECK(near565(at(50, y, LEGACY_W), 255, 255, 255), "kind %u in front of the wall is hidden (%04X)", kind, at(50, y, LEGACY_W));
        CHECK(near565(at(90, y, LEGACY_W), 255, 255, 255), "kind %u without a depth test is hidden (%04X)", kind, at(90, y, LEGACY_W));
        CHECK(near565(at(220, y, LEGACY_W), 255, 255, 255), "kind %u over nothing is hidden (%04X)", kind, at(220, y, LEGACY_W));
    }
    CHECK(near565(at(21, 140, LEGACY_W), 0, 0, 255) && near565(at(30, 140, LEGACY_W), 255, 255, 255) && near565(at(58, 140, LEGACY_W), 255, 255, 255),
          "a polygon that reaches the eye loses its depth away from it (%04X, %04X, %04X)", at(21, 140, LEGACY_W), at(30, 140, LEGACY_W),
          at(58, 140, LEGACY_W));
    CHECK(near565(at(30, 170, LEGACY_W), 0, 0, 255), "pixels behind the wall show through it (%04X)", at(30, 170, LEGACY_W));
    CHECK(near565(at(50, 170, LEGACY_W), 255, 0, 0) && near565(at(70, 170, LEGACY_W), 255, 0, 0),
          "pixels in front of the wall are hidden (%04X, %04X)", at(50, 170, LEGACY_W), at(70, 170, LEGACY_W));
    CHECK(near565(at(70, 161, LEGACY_W), 0, 0, 255), "unwritten pixels were drawn (%04X)", at(70, 161, LEGACY_W));
    CHECK(near565(at(210, 170, LEGACY_W), 255, 0, 0) && near565(at(250, 170, LEGACY_W), 255, 0, 0), "pixels over nothing are hidden (%04X, %04X)",
          at(210, 170, LEGACY_W), at(250, 170, LEGACY_W));

    /* None of it wrote depth: the scene at the wall's own depth covers it all. */
    draw_quad(&st, 0.0f, 0.0f, (float)w, (float)h, 0xFF00FF00u);
    CHECK(read_all(LEGACY_W, LEGACY_H), "the scene could not be read again");
    CHECK(near565(at(50, 30, LEGACY_W), 0, 255, 0) && near565(at(70, 170, LEGACY_W), 0, 255, 0), "the polygons wrote depth (%04X, %04X)",
          at(50, 30, LEGACY_W), at(70, 170, LEGACY_W));
}

/* A wall reaching past the camera hides what is behind it as the game's own fan, as ground and as a host-drawn mesh. */
static void test_near_wall(void) {
    static const char* const how[] = { "the game's fan", "the terrain mesh", "a mesh instance" };
    jpt_render_state_t st = flat_state();
    const jpt_terrain_mesh_t ground = nw_terrain();
    st.z_enable = st.z_write = 1;
    st.z_func = CMP_GREATEREQUAL;
    for (unsigned path = 0; path < 3; path++) {
        jpt_render_vertex_t v[4];
        int drawn;
        CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened for a near wall");
        if (path == 0) {
            nw_fan(v);
            drawn = d3d11_seam_draw(&st, JPT_PRIM_TRIANGLEFAN, v, 4, NULL, 0);
        } else if (path == 1) {
            const jpt_terrain_draw_t d = nw_terrain_draw();
            drawn = d3d11_seam_terrain_mesh(&ground) && d3d11_seam_terrain_draw(&st, &d);
        } else {
            nw_mesh_t m;
            nw_mesh(&m);
            drawn = d3d11_seam_mesh_draw(&st, &m.store, &m.draw);
        }
        CHECK(drawn, "%s was refused", how[path]);
        nw_behind(v);
        CHECK(d3d11_seam_draw(&st, JPT_PRIM_TRIANGLEFAN, v, 4, NULL, 0), "the picture behind %s was refused", how[path]);
        CHECK(read_all(LEGACY_W, LEGACY_H), "the near wall could not be read");
        for (unsigned i = 0; i < NW_PIXELS; i++) {
            const uint16_t got = at(nw_pixels[i].x, 120, LEGACY_W);
            CHECK(nw_pixels[i].wall ? near565(got, 255, 255, 255) : near565(got, 255, 0, 0), "%s at sx %u: %04X, expected the %s",
                  how[path], nw_pixels[i].x, got, nw_pixels[i].wall ? "wall" : "picture behind it");
        }
    }
}

static int mesh_case_draw(void* ctx, const jpt_render_state_t* state, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw) {
    (void)ctx;
    return d3d11_seam_mesh_draw(state, store, draw);
}

/* The mesh store's draws (mesh_gpu_cases.h), as run_mesh_instance_fixture in vulkan_render_tests.c. */
static void test_mesh_instances(void) {
    static mc_scene_t scene;
    jpt_render_tex_desc_t td = texture_desc(2, 2, 1);
    jpt_render_state_t st = flat_state();
    uint64_t texture;
    st.z_enable = st.z_write = 1;
    st.z_func = CMP_GREATEREQUAL;
    td.has_alpha = 1;
    texture = d3d11_seam_texture_create(&td, mc_texels);
    CHECK(texture != 0, "the cut-out texture was refused");
    mc_init(&scene);
    d3d11_seam_shade_fog(scene.fog_table, scene.fog_params, 1);
    for (unsigned step = 0; step < MC_STEPS; step++) {
        unsigned wrong;
        CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened for %s", mc_names[step]);
        wrong = mc_step(step, &scene, st, texture, mesh_case_draw, NULL);
        CHECK(!wrong, "%s: %u draws went wrong", mc_names[step], wrong);
        CHECK(read_all(LEGACY_W, LEGACY_H), "%s could not be read", mc_names[step]);
        for (unsigned i = 0; i < MC_PIXELS; i++) {
            const mc_pixel_t* e = &mc_pixels[i];
            if (e->step != step) continue;
            CHECK(near565(at(e->x, e->y, LEGACY_W), e->rgb >> 16, (e->rgb >> 8) & 255u, e->rgb & 255u), "%s at %u,%u: %04X, expected %06X",
                  mc_names[step], e->x, e->y, at(e->x, e->y, LEGACY_W), e->rgb);
        }
    }
    d3d11_seam_texture_destroy(texture);
}

static void test_texture_filtering(void) {
    const unsigned point = grey_pixels(D3DR_FILTER_POINT, TFILTER_LINEAR);
    const unsigned bilinear = grey_pixels(D3DR_FILTER_BILINEAR, TFILTER_POINT);
    const unsigned original = grey_pixels(D3DR_FILTER_ORIGINAL, TFILTER_LINEAR);
    CHECK(point == 0, "point filtering mixed %u pixels", point);
    CHECK(bilinear > 5000, "bilinear filtering mixed only %u pixels", bilinear);
    CHECK(original > 5000, "the game's own linear filter mixed only %u pixels", original);
}

/* All the index work a persistent index buffer could remove from polygons joined eight to a call (the list the draw
 * recorder writes, its bounds check, the renderer's 32-bit list and its copy to the buffer) against the draw itself. */
static void test_index_cost(uint64_t texture) {
    enum { POLYGONS = 4096, FAN = 6, TLVERTEX = 0x1C4, RUN = 8, REPS = 7 };
    static const unsigned sizes[RUN] = { 4, 3, 4, 5, 4, 3, 6, 4 };
    static jpt_render_vertex_t v[6];
    static uint16_t list[RUN * 12];
    static uint32_t wide[RUN * 12], copy[RUN * 12];
    jpt_render_state_t st = flat_state();
    double calls = 1e18, draw = 1e18, index = 1e18;
    unsigned long long bytes = 0;
    volatile uint32_t sink = 0;
    int ok = 1;
    for (int i = 0; i < 6; i++) {
        v[i].sx = 10.0f + (i == 1 || i == 2 ? 8.0f : 0.0f), v[i].sy = 10.0f + (float)(i >= 2 ? i : 0);
        v[i].sz = 0.5f, v[i].rhw = 1.0f, v[i].diffuse = 0xFFFFFFFFu, v[i].specular = 0xFF000000u;
    }
    st.has_texture = 1;
    st.texture_id = texture;
    for (int rep = 0; rep < REPS; rep++) {
        double t0;
        CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
        t0 = now_ns();
        for (int i = 0; i < POLYGONS; i++) ok &= d3d11_seam_draw_guest(&st, FAN, TLVERTEX, v, sizes[i % RUN], NULL, 0);
        if (now_ns() - t0 < calls) calls = now_ns() - t0;
        CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
        t0 = now_ns() - t0;
        if (t0 < draw) draw = t0;
        t0 = now_ns();
        bytes = 0;
        for (int i = 0; i < POLYGONS; i += RUN) {
            unsigned n = 0, base = 0, made;
            for (int k = 0; k < RUN; base += sizes[k], k++)
                for (unsigned t = 1; t + 1 < sizes[k]; t++) {
                    list[n++] = (uint16_t)(base + t);
                    list[n++] = (uint16_t)(base + t + 1);
                    list[n++] = (uint16_t)base;
                }
            for (unsigned k = 0; k < n; k++) ok &= list[k] < base;
            made = d3dt_indexed_triangles(4, list, n, (uint32_t)i, wide);
            memcpy(copy, wide, made * sizeof *wide);
            sink += copy[made - 1];
            bytes += made * sizeof *wide;
        }
        t0 = now_ns() - t0;
        if (t0 < index) index = t0;
    }
    CHECK(ok, "a draw of the run failed");
    printf("d3d11_seam_tests: %d polygons of 3 to 6 vertices, best of %d: draw calls %.0f ns each (%.0f ns with the present), all "
           "their index work %.1f ns each (%.1f%% of the calls), %llu index bytes (WARP)\n", POLYGONS, REPS, calls / POLYGONS,
           draw / POLYGONS, index / POLYGONS, 100.0 * index / calls, bytes);
}

/* Colours computed by vs_tl_shaded against the same colours computed on the processor, pixel by pixel. */
static void test_shaded_vertices(void) {
    enum { W = 128, H = 128, LIST = 4, TLVERTEX = 0x1C4 };
    static jpt_render_vertex_t shaded[W * H * 3], exact[W * H * 3];
    static uint32_t want[W * H];
    uint32_t count, moved;
    const uint32_t (*materials)[4];
    CHECK(d3d11_seam_shade_ready(), "the shaded vertex shader was not created");
    moved = shade_cases(shaded, exact, W, H);
    CHECK(moved != UINT32_MAX, "a fog alpha could not be encoded within one step");
    printf("d3d11_seam_tests: %u of %d fog alphas move by one step with the quantised table position\n", moved, W * H);
    materials = vertex_shade_table(&count);
    d3d11_seam_shade_fog(&vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
    d3d11_seam_shade_materials(materials, count);
    for (int pass = 0; pass < 3; pass++) {
        jpt_render_state_t st = flat_state();
        unsigned long different = 0, lit = 0;
        int largest = 0;
        st.specular_enable = pass > 0;
        st.fog_enable = pass == 2;
        st.fog_color = 0xFFFFFFFFu;
        for (int variant = 0; variant < 2; variant++) {
            CHECK(open_frame(LEGACY_W, LEGACY_H, 0xFF000000u), "no frame opened");
            st.shaded = (uint32_t)variant;
            CHECK(d3d11_seam_draw_guest(&st, LIST, TLVERTEX, variant ? shaded : exact, W * H * 3, NULL, 0), "a draw failed");
            CHECK(present_full(LEGACY_W, LEGACY_H, NULL, 0, 0), "the frame was not presented");
            for (unsigned y = 0; y < H; y++)
                for (unsigned x = 0; x < W; x++) {
                    const uint32_t got = shown(x, y);
                    if (!variant) {
                        want[y * W + x] = got;
                        lit += got != 0;
                        continue;
                    }
                    different += got != want[y * W + x];
                    for (int shift = 0; shift < 24; shift += 8) {
                        const int d = abs(channel(got, shift) - channel(want[y * W + x], shift));
                        largest = d > largest ? d : largest;
                    }
                }
        }
        printf("d3d11_seam_tests: shaded vertices, pass %d: %lu of %d pixels differ, largest channel difference %d (WARP)\n",
               pass, different, W * H, largest);
        CHECK(lit > W * H / 2u, "only %lu pixels of the reference are lit", lit);
        CHECK(largest <= (st.fog_enable ? 1 : 0), "pass %d: %lu pixels differ from the processor's colours, by up to %d", pass,
              different, largest);
    }
}

static void test_render_thread(void) {
    uint64_t green = 0;
    CHECK(start(640, 480, 1, D3DR_FILTER_POINT, JPT_AO_OFF, 1), "the seam did not start with a render thread");
    test_texture_validation(&green);
    test_frame(green);
    test_draw_cost(green);
    test_index_cost(green);
    test_presentation();
    test_scene_layers();
    test_video();
    test_texture_polygon();
    test_gouraud_polygon();
    test_polygon_depth();
    test_shaded_vertices();
    d3d11_seam_stop();
}

static int recreate_ground_device(void* context) {
    (void)context;
    d3d11_seam_stop();
    release_device();
    return start(LEGACY_W, LEGACY_H, 1, D3DR_FILTER_POINT, JPT_AO_OFF, 0);
}

static int native_seam(void* context, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw,
                       jpt_terrain_draw_t* redraw, uint8_t* pixels) {
    static int route;
    jpt_render_state_t state = flat_state();
    (void)context;
    if (!draw->fan && !route) {
        d3d11_seam_stop();
        release_device();
        if (!start(2560, 1440, 8, D3DR_FILTER_BILINEAR, JPT_AO_MEDIUM, 1)) return 0;
        if (!open_frame(2560, 1440, 0xFF000000u) || !present_full(2560, 1440, NULL, 0, 0)) return 0;
        if (!d3d11_seam_terrain_mesh(mesh)) return 0;
        d3d11_seam_shade_fog(&vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
        route = 1;
    } else if (draw->fan && route) {
        if (!recreate_ground_device(context)) return 0;
        route = 0;
    }
    state.z_enable = state.z_write = 1;
    state.z_func = CMP_GREATEREQUAL;
    state.tex_addr_u = state.tex_addr_v = 1;
    const unsigned w = route ? 2560u : LEGACY_W, h = route ? 1440u : LEGACY_H;
    if (route) {
        d3d11_seam_ao_params(JPT_AO_MEDIUM, 1);
        state.tex_min_filter = state.tex_mag_filter = TFILTER_LINEAR;
        state.fog_enable = 1;
        state.fog_color = AO_FOG;
    }
    if (!open_frame(w, h, 0xFF000000u)) return 0;
    const int drawn = d3d11_seam_terrain_draw(&state, draw) && (!redraw || d3d11_seam_terrain_draw(&state, redraw));
    if (!present_full(w, h, NULL, 0, 0) || !drawn || g_back_w != w || g_back_h != h) return 0;
    if (route) CHECK(d3d11rt_threaded(), "IJ terrain render thread");
    const uint32_t* crop = g_back + (route ? 240u * w + 1536u : 0u);
    for (unsigned y = 0; y < LEGACY_H; ++y)
        memcpy(pixels + 4u * y * LEGACY_W, crop + y * w, LEGACY_W * 4u);
    return 1;
}

int main(int argc, char** argv) {
    uint64_t green = 0, white;
    unsigned first;
    const int terrain_only = argc == 2 && !strcmp(argv[1], "--ij");
    test_before_start();
    if (terrain_only) goto terrain;
    if (!start(640, 480, 1, D3DR_FILTER_POINT, JPT_AO_OFF, 0)) {
        printf("FAIL: no WARP Direct3D 11 device could be created\n");
        return 1;
    }
    CHECK(d3d11_seam_active(), "the seam is not active after it started");
    first = d3d11_seam_generation();
    test_texture_validation(&green);
    test_frame(green);
    test_draw_cost(green);
    test_index_cost(green);
    test_cold_draw_cost(green);
    test_presentation();
    test_scene_layers();
    test_video();
    test_texture_polygon();
    test_gouraud_polygon();
    test_polygon_depth();
    test_shaded_vertices();
    d3d11_seam_texture_destroy(green);
    CHECK(!d3d11_seam_texture_alive(green), "a destroyed texture is alive");
    d3d11_seam_stop();
    CHECK(!d3d11_seam_active(), "the seam is active after it stopped");
    CHECK(!d3d11_seam_begin(LEGACY_W, LEGACY_H), "a frame opened after the seam stopped");

    CHECK(start(LEGACY_W, LEGACY_H, 1, D3DR_FILTER_POINT, JPT_AO_HIGH, 0), "the seam did not start again");
    CHECK(d3d11_seam_generation() != first, "a restart repeated the generation %u: old handles would alias new ones", first);
    CHECK(!d3d11_seam_texture_alive(green), "a handle of the previous run is alive");
    white = solid_texture(4, 4, 0xFFFFFFFFu, 1, 0);
    test_fog_and_sky(white);
    test_polygon_depth();
    test_near_wall();
    test_mesh_instances();
    test_state_changes();
    test_water();
    test_ambient_occlusion();
    test_resource_lifetime();
    test_device_loss();
    d3d11_seam_stop();

    test_msaa();
    test_texture_filtering();
    test_render_thread();
terrain:
    if (!start(LEGACY_W, LEGACY_H, 1, D3DR_FILTER_POINT, JPT_AO_OFF, 0)) return 1;
    CHECK(tf_terrain_activation(native_seam, NULL, 2, 1, recreate_ground_device), "D3D11 seam retail terrain activation and light");
    d3d11_seam_stop();
    release_device();
    free(g_back);

    printf("d3d11_seam_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
