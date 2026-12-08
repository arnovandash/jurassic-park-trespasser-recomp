/* The Linux presentation policy: where the guest's frame lands in the host window (jpt_presentation, letterboxed) for the sizes the
 * game and its users meet, how a host pixel maps back to a guest pixel, and the stable transition rule (a new guest screen size
 * only takes effect with the first frame of that size). Pure: the virtual backend shows nothing. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "debug_menu_layout.h"
#include "debug_menu_panel.h"
#include "jpt_config.h"
#include "jpt_display.h"
#include "jpt_window_fit.h"
#include "jpt_video_subtitles.h"
#include "jpt_sync.h"
#include "linux_overlay.h"
#include "linux_screen.h"
#include "linux_window.h"
#include "minimap.h"
#include "video_layout.h"
#include "vk_policy.h"
#include "vk_renderer.h"

static int g_checks, g_failures;

#define CHECK(cond, ...)                                                                                                \
    do {                                                                                                                \
        g_checks++;                                                                                                     \
        if (!(cond)) {                                                                                                  \
            g_failures++;                                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                 \
            printf(__VA_ARGS__);                                                                                        \
            printf("\n");                                                                                               \
        }                                                                                                               \
    } while (0)

static int view_is(lx_view_t v, int x, int y, int w, int h) { return v.x == x && v.y == y && v.w == w && v.h == h; }

static void test_views(void) {
    lx_view_t v;
    v = lx_present_view(640, 480, 640, 480, 0);
    CHECK(view_is(v, 0, 0, 640, 480), "640x480 in 640x480 fills the window (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(800, 600, 640, 480, 0);
    CHECK(view_is(v, 0, 0, 800, 600), "640x480 in 800x600 scales to 800x600 (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(1280, 720, 640, 480, 0);
    CHECK(view_is(v, 160, 0, 960, 720), "640x480 in 1280x720 is letterboxed 960x720 at x=160 (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(2560, 1440, 640, 480, 0);
    CHECK(view_is(v, 320, 0, 1920, 1440), "640x480 in 2560x1440 is 1920x1440 at x=320 (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(2560, 1440, 640, 480, 1);
    CHECK(view_is(v, 0, 0, 2560, 1440), "stretch fills the window");
    v = lx_present_view(640, 480, 1280, 720, 0);
    CHECK(view_is(v, 0, 60, 640, 360), "a 16:9 screen in a 4:3 window is bars above and below (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(0, 0, 640, 480, 0);
    CHECK(v.w >= 0 && v.h >= 0, "an empty window gives an empty view");
}

/* The 16:10 handheld screen (1280x800): 4:3 is centred with equal pillarbox bars, 16:10 fills it, and pointer/HUD/overlays fit. */
static void test_handheld_1280x800(void) {
    lx_view_t v = lx_present_view(1280, 800, 640, 480, 0);
    int gx = -1, gy = -1;
    CHECK(v.h == 800 && v.w >= 1066 && v.w <= 1067 && v.y == 0, "640x480 in 1280x800 is 1067x800 (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    CHECK(v.x >= 0 && v.x + v.w <= 1280 && v.x == (1280 - v.w) / 2, "centred with equal bars (x=%d)", v.x);
    CHECK(!lx_present_to_guest(1280, 800, 640, 480, 0, 50, 400, &gx, &gy), "left pillarbox bar is outside guest");
    CHECK(!lx_present_to_guest(1280, 800, 640, 480, 0, 1220, 400, &gx, &gy), "right pillarbox bar is outside guest");
    CHECK(lx_present_to_guest(1280, 800, 640, 480, 0, v.x, 0, &gx, &gy) && gx == 0 && gy == 0,
          "4:3 top-left maps to guest (0,0) (%d,%d)", gx, gy);
    CHECK(lx_present_to_guest(1280, 800, 640, 480, 0, v.x + v.w - 1, 799, &gx, &gy) && gx == 639 && gy == 479,
          "4:3 bottom-right maps to guest (639,479) (%d,%d)", gx, gy);
    CHECK(lx_present_to_guest(1280, 800, 640, 480, 0, 640, 400, &gx, &gy) && gx == 320 && gy == 240,
          "the centre of the window is the centre of the screen (%d,%d)", gx, gy);

    v = lx_present_view(1280, 800, 1280, 800, 0);
    CHECK(view_is(v, 0, 0, 1280, 800), "a 16:10 screen fills it (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(1280, 800, 960, 600, 0);
    CHECK(view_is(v, 0, 0, 1280, 800), "16:10 compat 960x600 fills 1280x800 (%d,%d %dx%d)", v.x, v.y, v.w, v.h);
    v = lx_present_view(1280, 800, 1280, 720, 0);
    CHECK(v.w == 1280 && v.h == 720 && v.y == 40, "a 16:9 screen has thin bars above and below (%d,%d %dx%d)", v.x, v.y, v.w, v.h);

    {
        const jpt_size_t native_16_10 = jpt_render_box(JPT_RENDER_NATIVE, jpt_aspect_index("16:10"), 1280, 800);
        const jpt_ui_canvas_t canvas = jpt_ui_canvas(1280, 800);
        const minimap_rect_t pic = { 0.0f, 0.0f, 1280.0f, 800.0f };
        minimap_frame_t mm;
        const dml_rect_t screen = { 0.0f, 0.0f, 1280.0f, 800.0f };
        dml_params_t dp;
        dml_layout_t dl;
        const jvs_rect_t vpic = { 106, 0, 1067, 800 };
        const jvs_rect_t sub = jvs_place(1280, 800, &vpic, 480, 48);

        CHECK(native_16_10.width == 1280 && native_16_10.height == 800, "Native 16:10 on 1280x800 is 1280x800");
        CHECK(fabs(jpt_hor_plus_scale(1280, 800) - 1.2) < 1e-6, "16:10 Hor+ scale is 1.2");
        CHECK(canvas.rect.left >= 106 && canvas.rect.right <= 1174 && canvas.rect.top == 0 && canvas.rect.bottom == 800,
              "UI canvas centred inside 1280x800 (%d..%d, %d..%d)", canvas.rect.left, canvas.rect.right, canvas.rect.top,
              canvas.rect.bottom);
        CHECK(minimap_place(&pic, 0.0f, 0.0f, 1.0f, &mm) && mm.cx - mm.radius >= 0.0f && mm.cy + mm.radius <= 800.0f,
              "minimap fits inside 1280x800");
        memset(&dp, 0, sizeof dp);
        dp.view_w = 1280.0f, dp.view_h = 800.0f, dp.em = 16.0f, dp.pad = 12.0f;
        dp.panel_w = dml_panel_width(1280.0f, 800.0f, 16.0f, 12.0f, 360.0f, 440.0f, 240.0f);
        dp.body_h = 620.0f, dp.footer_h = 36.0f;
        dml_layout(&dp, &dl);
        CHECK(dml_inside(&dl.panel, &screen) && dml_inside(&dl.close, &dl.panel) && dml_inside(&dl.footer, &dl.panel),
              "F10 panel stays inside 1280x800");
        CHECK(sub.x >= 0 && sub.y >= 0 && sub.x + sub.w <= 1280 && sub.y + sub.h <= 800,
              "video subtitles stay inside 1280x800 (%d,%d %dx%d)", sub.x, sub.y, sub.w, sub.h);
    }
}

static void test_mapping(void) {
    int gx = -1, gy = -1;
    CHECK(lx_present_to_guest(1280, 720, 640, 480, 0, 640, 360, &gx, &gy) && gx == 320 && gy == 240, "the centre of the window is the centre of the screen (%d,%d)", gx, gy);
    CHECK(!lx_present_to_guest(1280, 720, 640, 480, 0, 100, 300, &gx, &gy), "a pixel in the left bar is outside the screen");
    CHECK(lx_present_to_guest(1280, 720, 640, 480, 0, 160, 0, &gx, &gy) && gx == 0 && gy == 0, "the picture's top-left pixel is guest (0,0)");
    CHECK(lx_present_to_guest(1280, 720, 640, 480, 0, 1119, 719, &gx, &gy) && gx == 639 && gy == 479, "and its bottom-right pixel is guest (639,479) (%d,%d)", gx, gy);
    CHECK(lx_present_to_guest(640, 480, 640, 480, 0, 17, 33, &gx, &gy) && gx == 17 && gy == 33, "1:1 maps identically");
    CHECK(lx_present_to_guest(2560, 1440, 640, 480, 0, 1280, 720, &gx, &gy) && gx == 320 && gy == 240, "2560x1440 centre");
}

static void test_transition(void) {
    static uint8_t px[800 * 600 * 2];
    lx_frame_t f;
    int gx, gy;
    lx_virtual_reset();
    lx_screen_reset();
    lx_window_set_backend(NULL);
    CHECK(lx_screen_mode().width == 640 && lx_screen_mode().height == 480 && lx_screen_mode().bpp == 16, "the default guest screen is 640x480x16");
    CHECK(lx_screen_window_open("t", 1280, 720) && lx_virtual_state()->opened && lx_virtual_state()->width == 1280, "the host window is opened at its own size");
    CHECK(!strncmp(lx_virtual_state()->title, "Jurassic Park: Trespasser Recompiled | x64 | ", 45), "the host names its window as the x86 host does, not by the guest (%s)", lx_virtual_state()->title);
    f.pixels = px, f.width = 640, f.height = 480, f.pitch = 1280, f.format = LX_PF_RGB565, f.generation = 0;
    lx_screen_present(&f);
    CHECK(lx_virtual_state()->presents == 1 && lx_virtual_state()->last.width == 640, "a 640x480 frame is presented");
    CHECK(lx_screen_client_to_guest(640, 360, &gx, &gy) && gx == 320 && gy == 240, "the mouse maps through the 640x480 view");

    lx_screen_set_mode(800, 600, 16);
    CHECK(lx_screen_client_to_guest(640, 360, &gx, &gy) && gx == 320 && gy == 240, "a mode change alone does not move the view");
    lx_screen_present(&f);
    CHECK(lx_screen_client_to_guest(640, 360, &gx, &gy) && gx == 320 && gy == 240, "a frame of the old size does not commit the new screen");
    f.width = 800, f.height = 600, f.pitch = 1600;
    lx_screen_present(&f);
    CHECK(lx_screen_client_to_guest(640, 360, &gx, &gy) && gx == 400 && gy == 300, "the first 800x600 frame commits it: the centre is now (400,300) (%d,%d)", gx, gy);
    CHECK(lx_virtual_state()->last.generation == 1 && lx_screen_frames() == 3, "the frame carries its generation (%u), three frames in all", lx_virtual_state()->last.generation);

    lx_virtual_resize(1920, 1080);
    CHECK(lx_virtual_state()->width == 1920 && lx_screen_client_to_guest(960, 540, &gx, &gy) && gx == 400 && gy == 300, "the host size follows the user at once");
    lx_screen_guest_resized(640, 480);
    lx_screen_set_mode(1024, 768, 16);
    lx_screen_set_mode(640, 480, 16);
    CHECK(lx_virtual_state()->width == 1920 && lx_virtual_state()->height == 1080, "guest window and display-mode requests leave the user's window alone");
    lx_screen_window_close();
    CHECK(!lx_virtual_state()->opened, "the window closes");
}

typedef struct {
    int drawn, white, opaque, premultiplied_ok, top, bottom;
} layer_ink_t;

static layer_ink_t layer_ink(const uint8_t* rgba, int w, int h) {
    layer_ink_t k = { 0, 0, 0, 1, h, -1 };
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4u;
            if (p[0] > p[3] || p[1] > p[3] || p[2] > p[3]) k.premultiplied_ok = 0;
            if (!p[3]) continue;
            k.drawn++;
            k.opaque += p[3] == 255;
            k.white += p[0] == 255 && p[1] == 255 && p[2] == 255 && p[3] == 255;
            if (y < k.top) k.top = y;
            if (y > k.bottom) k.bottom = y;
        }
    return k;
}

/* The host's overlays are drawn at the size the picture is shown at, not at the guest's, for CPU frames and GPU scenes alike, and
 * the pointer reaches them in that layer's own pixels. */
static void test_native_overlay(void) {
    static uint8_t px[640 * 480 * 2];
    lx_frame_t f;
    const uint8_t* layer;
    int w = 0, h = 0, ox = -1, oy = -1, small_h, tall_h;
    layer_ink_t k;
    lx_virtual_reset();
    lx_screen_reset();
    lx_overlay_reset();
    lx_window_set_backend(NULL);
    CHECK(lx_screen_window_open("t", 1280, 720), "the host window is opened");
    memset(&f, 0, sizeof f);
    f.pixels = px, f.width = 640, f.height = 480, f.pitch = 1280, f.format = LX_PF_RGB565;
    lx_screen_present(&f);
    CHECK(!lx_virtual_overlay(&w, &h), "nothing to show: the frame carries no overlay");

    lx_overlay_notice("Quick Save", jpt_time_ms());
    lx_screen_present(&f);
    layer = lx_virtual_overlay(&w, &h);
    CHECK(layer && w == 960 && h == 720, "a 640x480 frame in 1280x720 carries its overlay at the view's 960x720, not at 640x480 (%dx%d)", w, h);
    CHECK(lx_virtual_state()->last.width == 640 && lx_virtual_state()->last_checksum != 0, "the guest's frame itself is presented as it is");
    k = layer ? layer_ink(layer, w, h) : (layer_ink_t){ 0, 0, 0, 0, 0, 0 };
    CHECK(k.drawn > 100 && k.white > 20 && k.premultiplied_ok, "the notice is white over its black outline, premultiplied (%d drawn, %d white)", k.drawn, k.white);
    CHECK(k.drawn < w * h / 8 && k.top > h * 3 / 4, "only the notice along the bottom is drawn, the rest is clear (rows %d..%d)", k.top, k.bottom);
    small_h = k.bottom - k.top;

    lx_virtual_resize(2560, 1440);
    lx_screen_present(&f);
    layer = lx_virtual_overlay(&w, &h);
    CHECK(layer && w == 1920 && h == 1440, "the overlay follows the window: 1920x1440 in 2560x1440 (%dx%d)", w, h);
    k = layer ? layer_ink(layer, w, h) : (layer_ink_t){ 0, 0, 0, 0, 0, 0 };
    tall_h = k.bottom - k.top;
    CHECK(tall_h >= small_h * 2, "and its text is rasterised at that size: %d rows tall against %d", tall_h, small_h);

    lx_screen_client_to_overlay(320 + 10, 7, &ox, &oy);
    CHECK(ox == 10 && oy == 7, "a client pixel reaches the layer less the view's offset (%d,%d)", ox, oy);
    lx_screen_guest_to_overlay(320, 240, &ox, &oy);
    CHECK(ox == 960 && oy == 720, "a guest pixel (the virtual cursor) reaches it scaled to the view (%d,%d)", ox, oy);

    lx_screen_present_scene(640, 480);
    layer = lx_virtual_overlay(&w, &h);
    CHECK(lx_virtual_state()->scene_overlay && layer && w == 1920 && h == 1440, "a GPU scene carries the same view-sized overlay (%dx%d)", w, h);
    lx_screen_window_close();
    lx_overlay_reset();
}

/* With a GPU renderer the counter and the menus are left to its own Dear ImGui pass (Direct3D 11 draws them on its device, as the
 * 32-bit host does): the CPU layer carries only what remains, and nothing when nothing remains. */
static void test_gpu_panel(void) {
    double fps = 0.0;
    lx_overlay_reset();
    lx_overlay_configure(1);
    lx_overlay_frame_presented(1000);
    lx_overlay_frame_presented(2100);
    CHECK(lx_overlay_fps(&fps) && fps > 0.0, "the counter has a rate after a second");
    lx_overlay_set_gpu_panel(1);
    CHECK(!lx_overlay_layer(320, 240, 1.0f, NULL, 2100) && lx_overlay_panel_due(),
          "the counter alone leaves no CPU layer to fill and upload: the renderer draws it");
    lx_overlay_notice("Quick Save", 2100);
    CHECK(lx_overlay_layer(320, 240, 1.0f, NULL, 2100) && lx_overlay_panel_due(), "a notice still comes on the CPU layer beside it");
    {
        dmp_gpu_draw_t gd;
        memset(&gd, 0, sizeof gd);
        CHECK(lx_overlay_build_panel_gpu(&gd, 320, 240) == 1 && gd.cmd_count > 0 && gd.vertex_count > 0 && gd.texture_count > 0 &&
                  gd.target_w == 320 && gd.target_h == 240 && gd.display_size[0] == 320.0f && gd.display_size[1] == 240.0f,
              "the pending panel comes as draw lists at the layer's size (%u commands)", gd.cmd_count);
    }
    lx_overlay_set_gpu_panel(0);
    CHECK(!lx_overlay_panel_due(), "a renderer that goes away takes the pending panel with it");
    {
        dmp_gpu_draw_t gd;
        CHECK(!lx_overlay_build_panel_gpu(&gd, 320, 240), "and no draw lists are built for it");
    }
    CHECK(lx_overlay_layer(320, 240, 1.0f, NULL, 9000) && !lx_overlay_panel_due(), "without one the counter is drawn on the CPU layer");
    lx_overlay_configure(0);
    lx_overlay_reset();
}

/* Where a GPU renderer draws the host's Dear ImGui overlay and lays its CPU layers: the picture's view in the window (the rectangle
 * linux_vulkan.c view_rect hands over), not the renderer's own picture rectangle. 4:3 and 16:9 screens, 2D frames and gameplay,
 * stretched and letterboxed, windowed and fullscreen sizes, 100, 150 and 225% display scale (1280x720 logical), a resize. */
static void test_gpu_ui_area(void) {
    static const int windows[][2] = { { 1280, 720 },  { 1920, 1080 }, { 2880, 1620 }, { 1024, 768 }, { 1536, 1152 },
                                      { 2304, 1728 }, { 2560, 1440 }, { 1280, 800 },  { 3840, 2160 } };
    static const int guests[][2] = { { 640, 480 }, { 1280, 720 }, { 1024, 768 }, { 1920, 1080 } };
    const float origin[2] = { 0.0f, 0.0f };
    int cases = 0, bad_area = 0, bad_clip = 0, bad_projection = 0;
    jpt_render_rect_t a;
    for (size_t wi = 0; wi < sizeof windows / sizeof windows[0]; wi++)
        for (size_t gi = 0; gi < sizeof guests / sizeof guests[0]; gi++)
            for (int stretch = 0; stretch < 2; stretch++) {
                const int ww = windows[wi][0], wh = windows[wi][1];
                const lx_view_t v = lx_present_view(ww, wh, guests[gi][0], guests[gi][1], stretch);
                const float norm[4] = { (float)v.x / (float)ww, (float)v.y / (float)wh, (float)(v.x + v.w) / (float)ww,
                                        (float)(v.y + v.h) / (float)wh };
                const float all[4] = { 0.0f, 0.0f, (float)v.w, (float)v.h }, left[4] = { 0.0f, 0.0f, (float)v.w / 2.0f, (float)v.h };
                const float size[2] = { (float)v.w, (float)v.h };
                float scale[2], translate[2];
                int32_t sc[4];
                cases++;
                jpt_vk_window_area(norm, (uint32_t)ww, (uint32_t)wh, &a);
                bad_area += a.x != v.x || a.y != v.y || (int)a.w != v.w || (int)a.h != v.h;
                bad_clip += !jpt_vk_ui_scissor(all, (uint32_t)v.w, (uint32_t)v.h, a.x, a.y, a.w, a.h, sc) || sc[0] != v.x ||
                            sc[1] != v.y || sc[2] != v.w || sc[3] != v.h;
                bad_clip += !jpt_vk_ui_scissor(left, (uint32_t)v.w, (uint32_t)v.h, a.x, a.y, a.w, a.h, sc) || sc[0] != v.x ||
                            sc[2] < v.w / 2 || sc[2] > v.w / 2 + 1 || sc[3] != v.h;
                jpt_vk_ui_projection(origin, size, scale, translate);
                bad_projection += fabsf(translate[0] + 1.0f) > 1e-6f || fabsf(translate[1] + 1.0f) > 1e-6f ||
                                  fabsf(size[0] * scale[0] + translate[0] - 1.0f) > 1e-5f ||
                                  fabsf(size[1] * scale[1] + translate[1] - 1.0f) > 1e-5f;
            }
    CHECK(cases == 72 && bad_area == 0, "the UI lands on the view in every case (%d of %d differ)", bad_area, cases);
    CHECK(bad_clip == 0, "a command's clip rectangle stays inside the view, scaled from the layer's pixels (%d wrong)", bad_clip);
    CHECK(bad_projection == 0, "the layer's corners are the view's corners (%d wrong)", bad_projection);
    {
        const lx_view_t v = lx_present_view(2560, 1440, 640, 480, 0);
        const float norm[4] = { (float)v.x / 2560.0f, 0.0f, (float)(v.x + v.w) / 2560.0f, 1.0f };
        jpt_vk_frame_geometry_t geom;
        jpt_vk_window_area(norm, 2560, 1440, &a);
        CHECK(a.x == 320 && a.w == 1920 && a.y == 0 && a.h == 1440, "a 4:3 frame letterboxed in 1440p: the UI covers 320..2240 only");
        jpt_vk_compute_geometry(640, 480, 1920, 1440, 2560, 1440, 0, &geom);
        CHECK(geom.present_rect.x == 320 && geom.present_rect.w == 1920,
              "the renderer's picture rectangle is that view already, so a view-relative rectangle inside it would shrink twice");
        jpt_vk_window_area(norm, 1920, 1080, &a);
        CHECK(a.x == 240 && a.w == 1440 && a.h == 1080, "the same rectangle follows a resized window (%d,%d %ux%u)", a.x, a.y, a.w, a.h);
    }
    {
        const float reversed[4] = { 0.8f, 0.0f, 0.2f, 1.0f }, outside[4] = { -0.5f, -1.0f, 2.0f, 3.0f };
        jpt_vk_window_area(NULL, 640, 480, &a);
        CHECK(!a.w && !a.h, "no rectangle, no area");
        jpt_vk_window_area(reversed, 640, 480, &a);
        CHECK(!a.w && !a.h, "an inverted rectangle draws nothing");
        jpt_vk_window_area(outside, 640, 480, &a);
        CHECK(a.x == 0 && a.y == 0 && a.w == 640 && a.h == 480, "a rectangle past the window is held to it");
    }
}

/* The HD video on a 64-bit host: one swap chain carries both pictures, so a present of the game's own picture under a covering
 * HD picture stays off the screen (the 32-bit host's video surface hides it), and the layout follows the window each frame. */
static void test_video_session(void) {
    vl_session_t s;
    vl_layout_t small, large;
    memset(&s, 0, sizeof s);
    vl_session_begin(&s);
    CHECK(!vl_session_holds(&s), "before the first HD frame the game's own presents reach the screen");
    vl_session_shown(&s, VL_SHOW_FRAME, 0, 1.0);
    CHECK(vl_session_holds(&s) && vl_session_holds(&s) && s.held == 2, "while the HD picture covers it they are held (%u)", s.held);
    vl_session_failed(&s);
    CHECK(!vl_session_holds(&s), "a failed HD picture gives the screen back to the game's own playback");
    vl_session_begin(&s);
    CHECK(s.held == 0, "a new video starts its counts again");
    vl_session_shown(&s, VL_SHOW_FRAME, 0, 1.0);
    vl_session_end(&s);
    CHECK(!vl_session_holds(&s) && vl_session_main_presented(&s), "after the player returns the game's next picture takes over");

    small = vl_layout(800, 600, 640, 348);
    large = vl_layout(1920, 1001, 640, 348);
    CHECK(small.video.w == 800 && small.video.h == 435 && small.video.y == 82, "the intro in 800x600 is 800x435 at y=82 (%dx%d at %d)",
          small.video.w, small.video.h, small.video.y);
    CHECK(large.video.h == 1001 && large.video.w == 1841 && large.video.x == 39 && large.side == 39,
          "maximised to 1920x1001 it is laid out again: 1841x1001 at x=39, the sides extended (%dx%d at %d)", large.video.w,
          large.video.h, large.video.x);
}

/* The window the settings ask for, fitted to the usable area of the monitor as dragons-crown-pro-pc fits it. */
static void test_window_request(void) {
    static const struct {
        int width, height, usable_w, usable_h;
        float scale;
        int w, h, x, y;
    } k[] = {
        { 1920, 1080, 1920, 1040, 1.0f, 1778, 1000, 71, 40 },
        { 1920, 1080, 2560, 1400, 1.0f, 1920, 1080, 320, 180 },
        { 1920, 1080, 3840, 2088, 1.5f, 1920, 1080, 960, 534 },
        { 3840, 2160, 3840, 2088, 1.5f, 3605, 2028, 117, 60 },
    };
    jpt_config_t cfg;
    lx_window_desc_t d;
    jpt_config_defaults(&cfg);
    lx_screen_window_request(&cfg, &d);
    CHECK(d.client_w == 1920 && d.client_h == 1080 && !d.fullscreen && d.resizable && d.monitor == 1,
          "the default request is a resizable 1920x1080 window on monitor 1 (%dx%d)", d.client_w, d.client_h);
    cfg.borderless = 1, cfg.monitor = 2;
    jpt_config_apply(&cfg, JPT_KEY_WINDOW_SIZE, "2560x1440");
    lx_screen_window_request(&cfg, &d);
    CHECK(d.client_w == 2560 && d.client_h == 1440 && d.fullscreen && d.monitor == 2,
          "borderless keeps the windowed size it returns to (%dx%d)", d.client_w, d.client_h);
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        const jpt_window_fit_t f = jpt_fit_window_to_area(k[i].width, k[i].height, jpt_estimated_borders(k[i].scale), 0, 0,
                                                          k[i].usable_w, k[i].usable_h);
        CHECK(f.width == k[i].w && f.height == k[i].h && f.x == k[i].x && f.y == k[i].y, "fit %zu: %dx%d at %d,%d", i, f.width,
              f.height, f.x, f.y);
    }
}

static int s_load_holding;
static int load_holding(void) { return s_load_holding; }

/* Presents around a level load keep the last picture on screen, 2D frames and scenes alike. */
static void test_load_hold(void) {
    static uint8_t px[640 * 480 * 2];
    lx_frame_t f;
    unsigned presents, scenes;
    lx_virtual_reset();
    lx_screen_reset();
    lx_window_set_backend(NULL);
    CHECK(lx_screen_window_open("t", 1280, 720), "the host window is opened");
    memset(&f, 0, sizeof f);
    f.pixels = px, f.width = 640, f.height = 480, f.pitch = 1280, f.format = LX_PF_RGB565;
    lx_screen_present(&f);
    presents = lx_virtual_state()->presents, scenes = lx_virtual_state()->scene_presents;
    s_load_holding = 1;
    lx_screen_set_load_hold(load_holding);
    lx_screen_present(&f);
    lx_screen_present_scene(640, 480);
    CHECK(lx_virtual_state()->presents == presents && lx_virtual_state()->scene_presents == scenes, "held presents reach no window");
    s_load_holding = 0;
    lx_screen_present(&f);
    lx_screen_present_scene(640, 480);
    CHECK(lx_virtual_state()->presents == presents + 1 && lx_virtual_state()->scene_presents == scenes + 1, "released presents are shown");
    lx_screen_set_load_hold(NULL);
    lx_screen_window_close();
}

int main(void) {
    test_views();
    test_handheld_1280x800();
    test_mapping();
    test_transition();
    test_native_overlay();
    test_gpu_panel();
    test_gpu_ui_area();
    test_video_session();
    test_window_request();
    test_load_hold();
    printf("linux_present_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
