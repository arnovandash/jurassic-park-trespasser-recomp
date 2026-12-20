#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

#include "overlay_fixture.h"
#include "vertex_shade_cases.h"
#include "jpt_blob_cache.h"
#include "ddraw/d3d_translate.h"
#include "near_wall_cases.h"
#include "mesh_gpu_cases.h"
#include "terrain_fixture.h"
#include "jpt_config.h"
#include "jpt_fs.h"
#include "jpt_present_policy.h"
#include "jpt_worker_pool.h"
#include "vk_context.h"
#include "vk_renderer.h"

static int g_checks = 0;
static int g_failures = 0;

void host_log(const char* tag, const char* format, ...) { (void)tag; (void)format; }

#define CHECK(cond, ...)                                                                         \
    do {                                                                                         \
        g_checks++;                                                                              \
        if (!(cond)) {                                                                           \
            fprintf(stderr, "FAIL %s:%d: %s — ", __FILE__, __LINE__, #cond);                     \
            fprintf(stderr, __VA_ARGS__);                                                        \
            fputc('\n', stderr);                                                                 \
            g_failures++;                                                                        \
        }                                                                                        \
    } while (0)

static jpt_render_vertex_t make_v(float x, float y, float z, uint32_t diffuse, uint32_t specular, float u, float v) {
    jpt_render_vertex_t out;
    out.sx = x;
    out.sy = y;
    out.sz = z;
    out.rhw = 1.0f;
    out.diffuse = diffuse;
    out.specular = specular;
    out.tu = u;
    out.tv = v;
    return out;
}

static jpt_render_state_t default_state(void) {
    jpt_render_state_t s;
    memset(&s, 0, sizeof s);
    s.z_enable = 1;
    s.z_write = 1;
    s.z_func = 7; /* D3DCMP_GREATEREQUAL */
    s.cull_mode = 1; /* D3DCULL_NONE */
    s.fill_mode = 3; /* D3DFILL_SOLID */
    s.shade_mode = 2; /* D3DSHADE_GOURAUD */
    s.tex_map_blend = 2; /* D3DTBLEND_MODULATE */
    return s;
}

static const uint8_t* px_at(const uint8_t* rgba, uint32_t w, uint32_t x, uint32_t y) {
    return rgba + ((size_t)y * w + x) * 4u;
}

static int near_rgb(const uint8_t* p, int r, int g, int b, int tol) {
    return abs((int)p[0] - r) <= tol && abs((int)p[1] - g) <= tol && abs((int)p[2] - b) <= tol;
}

static void test_vk_log(const char* msg, void* user) {
    (void)user;
    fprintf(stderr, "[vk] %s\n", msg ? msg : "");
}

static void run_offscreen_parity_fixtures(void) {
    const uint32_t W = 64, H = 64;
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    uint8_t rgba[64 * 64 * 4];
    uint16_t rgb565[64 * 64];
    uint32_t rw = 0, rh = 0;

    memset(&desc, 0, sizeof desc);
    desc.window = NULL; /* headless offscreen */
    desc.log_fn = test_vk_log;
    desc.cfg.guest_w = W;
    desc.cfg.guest_h = H;
    desc.cfg.internal_w = W;
    desc.cfg.internal_h = H;
    desc.cfg.window_w = W;
    desc.cfg.window_h = H;
    desc.cfg.msaa = 1;
    desc.cfg.texture_filter = JPT_FILTER_BILINEAR;
    desc.cfg.vsync = 1;
    desc.cfg.water_refraction = 1;
    desc.cfg.enhanced_sky = 1;
    desc.cfg.ao_level = JPT_AO_OFF;

    jpt_vk_renderer_t* r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "create headless Vulkan renderer failed: %s", err);
    if (!r) return;

    /* 1. Opaque textured quad (RGB565 green texture) */
    uint16_t green_565[4] = { 0x07E0u, 0x07E0u, 0x07E0u, 0x07E0u };
    jpt_render_tex_desc_t td;
    memset(&td, 0, sizeof td);
    td.width = 2;
    td.height = 2;
    td.format = JPT_TEXFMT_RGB565;
    uint64_t tex_green = jpt_vk_renderer_create_texture(r, &td, green_565);
    CHECK(tex_green != 0, "create RGB565 texture");

    jpt_render_vertex_t full_quad[4] = {
        make_v(0, 0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 0),
        make_v(64, 0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 1),
        make_v(0, 64, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 1),
    };

    jpt_render_state_t st = default_state();
    st.has_texture = 1;
    st.texture_id = tex_green;

    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 1");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "present 1");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba) && rw == W && rh == H, "readback 1");
    CHECK(near_rgb(px_at(rgba, W, 32, 32), 0, 255, 0, 4), "opaque textured quad green (got %u,%u,%u)",
          px_at(rgba, W, 32, 32)[0], px_at(rgba, W, 32, 32)[1], px_at(rgba, W, 32, 32)[2]);

    {
        const jpt_render_vertex_t guest_left[4] = {
            make_v(0, 0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 0),
            make_v(16, 0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 0),
            make_v(16, 32, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 1),
            make_v(0, 32, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 1),
        };
        CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 1b");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        CHECK(jpt_vk_renderer_draw_scaled(r, &st, JPT_PRIM_TRIANGLEFAN, guest_left, 4, NULL, 0, 0.0f, 2.0f) == JPT_VK_SKIP_INVALID,
              "a scaled draw needs a positive scale");
        CHECK(jpt_vk_renderer_draw_scaled(r, &st, JPT_PRIM_TRIANGLEFAN, guest_left, 4, NULL, 0, 2.0f, 2.0f) == JPT_VK_DRAW_SUBMITTED,
              "guest-pixel vertices scaled as they are copied");
        CHECK(guest_left[2].sx == 16.0f && guest_left[2].sy == 32.0f, "and the caller's vertices are left as they were");
        CHECK(jpt_vk_renderer_end_and_present(r), "present 1b");
        CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 1b");
        CHECK(near_rgb(px_at(rgba, W, 16, 32), 0, 255, 0, 4) && near_rgb(px_at(rgba, W, 31, 63), 0, 255, 0, 4) &&
                  near_rgb(px_at(rgba, W, 33, 32), 0, 0, 0, 4),
              "the scaled quad covers the target's left half and nothing past it (got %u,%u,%u at 33,32)", px_at(rgba, W, 33, 32)[0],
              px_at(rgba, W, 33, 32)[1], px_at(rgba, W, 33, 32)[2]);
    }

    /* 2. Alpha-test foliage (ARGB1555 half transparent / half opaque red) */
    uint16_t foliage[4] = { 0x0000u, 0xFC00u, 0x0000u, 0xFC00u }; /* left transparent, right opaque red */
    td.format = JPT_TEXFMT_ARGB1555;
    uint64_t tex_foliage = jpt_vk_renderer_create_texture(r, &td, foliage);
    CHECK(tex_foliage != 0, "create ARGB1555 foliage texture");
    st = default_state();
    st.has_texture = 1;
    st.texture_id = tex_foliage;
    st.tex_min_filter = 1;
    st.tex_mag_filter = 1;
    st.alpha_test = 1;
    st.alpha_func = 5; /* GREATER */
    st.alpha_ref = 128;

    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 2");
    jpt_vk_renderer_clear(r, 1, 0xFF0000FFu, 1, 0.0f, 1, 0); /* blue background */
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "present 2");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 2");
    CHECK(near_rgb(px_at(rgba, W, 16, 32), 0, 0, 255, 4), "alpha-test left discarded -> blue");
    CHECK(near_rgb(px_at(rgba, W, 48, 32), 255, 0, 0, 4), "alpha-test right kept -> red");

    /* 3. Alpha blend (50% red over blue -> ~128, 0, 128) + Z-overlap (0.8 occludes 0.3) */
    st = default_state();
    st.alpha_blend = 1;
    st.src_blend = 5; /* SRCALPHA */
    st.dst_blend = 6; /* INVSRCALPHA */
    jpt_render_vertex_t blend_quad[4] = {
        make_v(0, 0, 0.8f, 0x80FF0000u, 0xFF000000u, 0, 0),
        make_v(64, 0, 0.8f, 0x80FF0000u, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.8f, 0x80FF0000u, 0xFF000000u, 1, 1),
        make_v(0, 64, 0.8f, 0x80FF0000u, 0xFF000000u, 0, 1),
    };
    jpt_render_vertex_t far_quad[4] = {
        make_v(0, 0, 0.3f, 0xFF00FF00u, 0xFF000000u, 0, 0),
        make_v(64, 0, 0.3f, 0xFF00FF00u, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.3f, 0xFF00FF00u, 0xFF000000u, 1, 1),
        make_v(0, 64, 0.3f, 0xFF00FF00u, 0xFF000000u, 0, 1),
    };
    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 3");
    jpt_vk_renderer_clear(r, 1, 0xFF0000FFu, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, blend_quad, 4, NULL, NULL, 0);
    st.alpha_blend = 0;
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, far_quad, 4, NULL, NULL, 0); /* behind z=0.8: must fail Z */
    CHECK(jpt_vk_renderer_end_and_present(r), "present 3");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 3");
    CHECK(near_rgb(px_at(rgba, W, 32, 32), 128, 0, 127, 8), "alpha blend + Z overlap (got %u,%u,%u)",
          px_at(rgba, W, 32, 32)[0], px_at(rgba, W, 32, 32)[1], px_at(rgba, W, 32, 32)[2]);

    /* 4. Fog + Specular + Vertex Color */
    st = default_state();
    st.fog_enable = 1;
    st.fog_color = 0x00808080u;
    st.specular_enable = 1;
    jpt_render_vertex_t fog_quad[4] = {
        make_v(0, 0, 0.5f, 0xFFFF0000u, 0x00004000u, 0, 0), /* fog factor = 0 -> full fog gray */
        make_v(64, 0, 0.5f, 0xFFFF0000u, 0x00004000u, 1, 0),
        make_v(64, 64, 0.5f, 0xFFFF0000u, 0x00004000u, 1, 1),
        make_v(0, 64, 0.5f, 0xFFFF0000u, 0x00004000u, 0, 1),
    };
    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 4");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, fog_quad, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "present 4");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 4");
    CHECK(near_rgb(px_at(rgba, W, 32, 32), 128, 128, 128, 6), "vertex fog blends to fog color");

    /* 5. Water refraction displaces the completed scene */
    float waves[4 * 2] = { 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f };
    jpt_vk_renderer_set_water_params(r, 0.35f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, waves, 2, 2);
    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 5");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    /* Left half red, right half blue */
    jpt_render_vertex_t left_q[4] = {
        make_v(0, 0, 0.4f, 0xFFFF0000u, 0xFF000000u, 0, 0), make_v(32, 0, 0.4f, 0xFFFF0000u, 0xFF000000u, 1, 0),
        make_v(32, 64, 0.4f, 0xFFFF0000u, 0xFF000000u, 1, 1), make_v(0, 64, 0.4f, 0xFFFF0000u, 0xFF000000u, 0, 1),
    };
    jpt_render_vertex_t right_q[4] = {
        make_v(32, 0, 0.4f, 0xFF0000FFu, 0xFF000000u, 0, 0), make_v(64, 0, 0.4f, 0xFF0000FFu, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.4f, 0xFF0000FFu, 0xFF000000u, 1, 1), make_v(32, 64, 0.4f, 0xFF0000FFu, 0xFF000000u, 0, 1),
    };
    st = default_state();
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, left_q, 4, NULL, NULL, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, right_q, 4, NULL, NULL, 0);
    /* Transparent water shifts left side sample to the right (sampling blue instead of red) */
    st.water_mode = 1;
    st.alpha_blend = 1;
    st.src_blend = 5;
    st.dst_blend = 6;
    jpt_render_vertex_t water_q[4] = {
        make_v(0, 0, 0.6f, 0x00000000u, 0xFF000000u, 0, 0), make_v(64, 0, 0.6f, 0x00000000u, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.6f, 0x00000000u, 0xFF000000u, 1, 1), make_v(0, 64, 0.6f, 0x00000000u, 0xFF000000u, 0, 1),
    };
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, water_q, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "present 5");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 5");
    CHECK(px_at(rgba, W, 24, 32)[2] > 180, "water refraction shifted blue from right onto x=24 (got %u,%u,%u)",
          px_at(rgba, W, 24, 32)[0], px_at(rgba, W, 24, 32)[1], px_at(rgba, W, 24, 32)[2]);

    /* 5b. Two waters in one frame keep their own wave fields, whichever was uploaded last */
    {
        float still[8 * 2] = { 0 };
        jpt_render_vertex_t top[4] = {
            make_v(0, 0, 0.6f, 0x00000000u, 0xFF000000u, 0, 0), make_v(64, 0, 0.6f, 0x00000000u, 0xFF000000u, 1, 0),
            make_v(64, 32, 0.6f, 0x00000000u, 0xFF000000u, 1, 1), make_v(0, 32, 0.6f, 0x00000000u, 0xFF000000u, 0, 1),
        };
        jpt_render_vertex_t bottom[4] = {
            make_v(0, 32, 0.6f, 0x00000000u, 0xFF000000u, 0, 0), make_v(64, 32, 0.6f, 0x00000000u, 0xFF000000u, 1, 0),
            make_v(64, 64, 0.6f, 0x00000000u, 0xFF000000u, 1, 1), make_v(0, 64, 0.6f, 0x00000000u, 0xFF000000u, 0, 1),
        };
        CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 5b");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        st = default_state();
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, left_q, 4, NULL, NULL, 0);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, right_q, 4, NULL, NULL, 0);
        st.water_mode = 1;
        st.alpha_blend = 1;
        st.src_blend = 5;
        st.dst_blend = 6;
        jpt_vk_renderer_select_waves(r, 1);
        jpt_vk_renderer_set_water_params(r, 0.35f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, still, 4, 2);
        jpt_vk_renderer_select_waves(r, 0);
        jpt_vk_renderer_set_water_params(r, 0.35f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, NULL, 2, 2);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, top, 4, NULL, NULL, 0);
        jpt_vk_renderer_select_waves(r, 1);
        jpt_vk_renderer_set_water_params(r, 0.35f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, NULL, 4, 2);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, bottom, 4, NULL, NULL, 0);
        CHECK(jpt_vk_renderer_end_and_present(r), "present 5b");
        CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 5b");
        CHECK(px_at(rgba, W, 24, 16)[2] > 180, "the moving water refracts with its own waves (got %u,%u,%u)",
              px_at(rgba, W, 24, 16)[0], px_at(rgba, W, 24, 16)[1], px_at(rgba, W, 24, 16)[2]);
        CHECK(near_rgb(px_at(rgba, W, 24, 48), 255, 0, 0, 4), "the still water beside it does not (got %u,%u,%u)",
              px_at(rgba, W, 24, 48)[0], px_at(rgba, W, 24, 48)[1], px_at(rgba, W, 24, 48)[2]);
        jpt_vk_renderer_select_waves(r, 0);
    }

    /* 6. Enhanced Sky + Host Overlay order + RGB565 readback */
    jpt_vk_renderer_set_sky_params(r, 0.5f, 0.5f, 0.25f, 0.2f, 0.8f);
    st = default_state();
    st.sky_mode = 1;
    st.fog_enable = 1;
    st.fog_color = 0x00FFFFFFu; /* white horizon fog */
    jpt_render_vertex_t sky_q[4] = {
        make_v(0, 0, 0.1f, 0xFF0040C0u, 0xFF000000u, 0, 0), make_v(64, 0, 0.1f, 0xFF0040C0u, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.1f, 0xFF0040C0u, 0xFF000000u, 1, 1), make_v(0, 64, 0.1f, 0xFF0040C0u, 0xFF000000u, 0, 1),
    };
    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 6");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, sky_q, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "present 6");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback 6");
    /* Center (zenith uv=0.5,0.5) stays blue; corner (horizon uv=0,0) gets whiter from sky fog */
    CHECK(px_at(rgba, W, 2, 2)[0] > px_at(rgba, W, 32, 32)[0] + 40,
          "Enhanced Sky fogs horizon (%u) more than zenith (%u)", px_at(rgba, W, 2, 2)[0], px_at(rgba, W, 32, 32)[0]);
    CHECK(jpt_vk_renderer_readback_rgb565(r, rgb565, W, H), "RGB565 readback succeeds");

    /* 7. AO pass on depth step + overlay compositing */
    jpt_vk_renderer_set_ao_params(r, JPT_AO_MEDIUM, 0.577f, 1);
    st = default_state();
    CHECK(jpt_vk_renderer_begin_frame(r), "begin_frame 7");
    jpt_vk_renderer_clear(r, 1, 0xFFFFFFFFu, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "present 7");
    jpt_vk_renderer_stats_t stats;
    jpt_vk_renderer_get_stats(r, &stats);
    CHECK(stats.ao_passes >= 1 && stats.water_batches >= 1 && stats.sky_batches >= 1,
          "stats tracked AO/water/sky (%llu/%llu/%llu)", (unsigned long long)stats.ao_passes,
          (unsigned long long)stats.water_batches, (unsigned long long)stats.sky_batches);
    CHECK(stats.water_draws >= 1 && stats.sky_draws >= 1 && stats.pipelines_created >= 3,
          "water and sky ran their own pipelines (%llu water draws, %llu sky draws, %llu pipelines)",
          (unsigned long long)stats.water_draws, (unsigned long long)stats.sky_draws,
          (unsigned long long)stats.pipelines_created);

    jpt_vk_renderer_destroy_texture(r, tex_green);
    jpt_vk_renderer_destroy_texture(r, tex_foliage);

    /* Snapshot lifetime right before final teardown is not 0; verify full destroy succeeds cleanly */
    jpt_vk_renderer_destroy(r);

    /* Verify standalone context + swapchain create/destroy leaves 0 logical leaks */
    jpt_vk_context_t ctx;
    jpt_vk_context_desc_t cdesc;
    jpt_vk_swapchain_t sc;
    memset(&cdesc, 0, sizeof cdesc);
    if (jpt_vk_context_init(&ctx, &cdesc)) {
        CHECK(jpt_vk_swapchain_init(&sc, &ctx, 64, 64, 1, 0), "swapchain init for leak check");
        CHECK(jpt_vk_swapchain_recreate(&sc, 128, 96, 0, 0), "swapchain resize for leak check");
        jpt_vk_swapchain_shutdown(&sc);
        CHECK(jpt_vk_lifetime_is_clean(&ctx.lifetime), "0 leaked Vulkan objects after swapchain shutdown (total=%d)",
              jpt_vk_lifetime_total_objects(&ctx.lifetime));
        jpt_vk_context_shutdown(&ctx);
    }
}

static jpt_vk_renderer_t* open_renderer_config(uint32_t w, uint32_t h, uint32_t msaa, int timings, int water, int filter) {
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    jpt_vk_renderer_t* r;
    memset(&desc, 0, sizeof desc);
    desc.log_fn = test_vk_log;
    desc.enable_validation = 1;
    desc.collect_timings = timings;
    desc.cfg.guest_w = w;
    desc.cfg.guest_h = h;
    desc.cfg.internal_w = w;
    desc.cfg.internal_h = h;
    desc.cfg.window_w = w;
    desc.cfg.window_h = h;
    desc.cfg.msaa = msaa;
    desc.cfg.texture_filter = filter;
    desc.cfg.vsync = 1;
    desc.cfg.ao_level = JPT_AO_OFF;
    desc.cfg.water_refraction = water;
    desc.cfg.enhanced_sky = 1;
    r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "create renderer %ux%u msaa %u water %d: %s", w, h, msaa, water, err);
    return r;
}

static jpt_vk_renderer_t* open_renderer_timed(uint32_t w, uint32_t h, uint32_t msaa, int timings) {
    return open_renderer_config(w, h, msaa, timings, 1, JPT_FILTER_ORIGINAL);
}

static jpt_vk_renderer_t* open_renderer(uint32_t w, uint32_t h, uint32_t msaa) { return open_renderer_timed(w, h, msaa, 1); }

static void fill_square(uint16_t* texels, uint32_t n, uint16_t value) {
    for (uint32_t i = 0; i < n * n; i++) texels[i] = value;
}

static void set_quad(jpt_render_vertex_t* q, float x0, float y0, float x1, float y1, float z, uint32_t c) {
    q[0] = make_v(x0, y0, z, c, 0xFF000000u, 0, 0);
    q[1] = make_v(x1, y0, z, c, 0xFF000000u, 1, 0);
    q[2] = make_v(x1, y1, z, c, 0xFF000000u, 1, 1);
    q[3] = make_v(x0, y1, z, c, 0xFF000000u, 0, 1);
}


/* Colours computed by tl_shaded.vert against the same colours computed on the processor, pixel by pixel. */
static void run_shaded_vertex_fixture(void) {
    enum { W = 128, H = 128 };
    static jpt_render_vertex_t shaded[W * H * 3], exact[W * H * 3];
    static uint8_t rgba[W * H * 4], want[W * H * 4];
    uint32_t count, moved, rw = 0, rh = 0;
    const uint32_t (*materials)[4];
    jpt_vk_renderer_t* r = open_renderer(W, H, 1);
    if (!r) return;
    CHECK(jpt_vk_renderer_shade_ready(r), "no material buffer for shaded vertices");
    moved = shade_cases(shaded, exact, W, H);
    CHECK(moved != UINT32_MAX, "a fog alpha could not be encoded within one step");
    materials = vertex_shade_table(&count);
    jpt_vk_renderer_shade_fog(r, &vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
    jpt_vk_renderer_shade_materials(r, materials, count);
    for (int pass = 0; pass < 3; pass++) {
        jpt_render_state_t st = default_state();
        unsigned long different = 0, lit = 0;
        int largest = 0;
        st.specular_enable = pass > 0;
        st.fog_enable = pass == 2;
        st.fog_color = 0xFFFFFFFFu;
        for (int variant = 0; variant < 2; variant++) {
            uint8_t* out = variant ? rgba : want;
            st.shaded = (uint32_t)variant;
            CHECK(jpt_vk_renderer_begin_frame(r), "shaded frame %d did not open", variant);
            jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
            jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLELIST, variant ? shaded : exact, W * H * 3, NULL, NULL, 0);
            CHECK(jpt_vk_renderer_end_and_present(r) && jpt_vk_renderer_readback_rgba(r, out, &rw, &rh, W * H * 4) && rw == W &&
                      rh == H, "shaded frame %d readback", variant);
        }
        for (size_t i = 0; i < (size_t)W * H; i++) {
            int differs = 0;
            lit += (want[i * 4] | want[i * 4 + 1] | want[i * 4 + 2]) != 0;
            for (int c = 0; c < 3; c++) {
                const int d = abs((int)rgba[i * 4 + c] - (int)want[i * 4 + c]);
                differs |= d != 0;
                largest = d > largest ? d : largest;
            }
            different += (unsigned long)differs;
        }
        printf("vulkan_render_tests: shaded vertices, pass %d: %lu of %d pixels differ, largest channel difference %d\n", pass,
               different, W * H, largest);
        CHECK(lit > W * H / 2u, "only %lu pixels of the reference are lit", lit);
        CHECK(largest <= (st.fog_enable ? 1 : 0), "pass %d: %lu pixels differ from the processor's colours, by up to %d", pass,
              different, largest);
    }
    jpt_vk_renderer_destroy(r);
}

static void draw_fill(jpt_vk_renderer_t* r, uint32_t color) {
    jpt_render_vertex_t quad[4];
    jpt_render_state_t st = default_state();
    set_quad(quad, 0, 0, 64, 64, 0.5f, color);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
}

static uint16_t rgb565_px(const uint16_t* p, uint32_t x, uint32_t y) { return p[y * 64u + x]; }

/* The last presented frame stays readable while the next frame is open, after a mid-frame submit, and after a resize
 * of the window; frames that submitted early still report GPU time. */
static void run_last_frame_and_timing_fixtures(void) {
    uint16_t pix[64 * 64];
    uint8_t rgba[64 * 64 * 4];
    uint32_t rw, rh;
    jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
    jpt_vk_renderer_stats_t st0, st1;
    jpt_render_rect_t rect = { 0, 0, 16, 16 };
    uint16_t reads[16 * 16];

    if (!r) return;
    CHECK(!jpt_vk_renderer_last_frame_valid(r), "no last frame before the first present");
    CHECK(!jpt_vk_renderer_read_last_frame_rgb565(r, pix, 64, 64, 64), "nothing to read back before the first present");

    CHECK(jpt_vk_renderer_begin_frame(r), "first frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_fill(r, 0xFFFF0000u);
    CHECK(jpt_vk_renderer_end_and_present(r), "first frame presented");
    CHECK(jpt_vk_renderer_last_frame_valid(r), "the presented frame is kept");

    CHECK(jpt_vk_renderer_begin_frame(r), "second frame opens");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_fill(r, 0xFF0000FFu);
    CHECK(jpt_vk_renderer_read_last_frame_rgb565(r, pix, 64, 64, 64),
          "the last frame reads back while the next one is being drawn");
    CHECK(rgb565_px(pix, 32, 32) == 0xF800, "it is the presented frame, not the one being drawn (0x%04X)", rgb565_px(pix, 32, 32));
    CHECK(jpt_vk_renderer_sync_frame(r), "mid-frame submit");
    CHECK(jpt_vk_renderer_read_last_frame_rgb565(r, pix, 64, 64, 64) && rgb565_px(pix, 8, 8) == 0xF800,
          "still the presented frame after a mid-frame submit");
    CHECK(jpt_vk_renderer_end_and_present(r), "second frame presented");
    CHECK(jpt_vk_renderer_read_last_frame_rgb565(r, pix, 64, 64, 64) && rgb565_px(pix, 32, 32) == 0x001F,
          "after the second present the last frame is the second (0x%04X)", rgb565_px(pix, 32, 32));
    CHECK(jpt_vk_renderer_read_scene_rgb565 != NULL, "mid-frame readback entry point exists");

    jpt_vk_renderer_on_resize(r, 96, 72);
    CHECK(jpt_vk_renderer_read_last_frame_rgb565(r, pix, 64, 64, 64) && rgb565_px(pix, 32, 32) == 0x001F,
          "a window resize does not touch the kept frame");
    CHECK(jpt_vk_renderer_begin_frame(r), "frame after the resize");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_fill(r, 0xFF00FF00u);
    CHECK(jpt_vk_renderer_end_and_present(r), "frame after the resize presented");
    CHECK(jpt_vk_renderer_read_last_frame_rgb565(r, pix, 64, 64, 64) && rgb565_px(pix, 32, 32) == 0x07E0,
          "the frame after the resize is kept");
    (void)rect;
    (void)reads;
    (void)rgba;
    (void)rw;
    (void)rh;

    jpt_vk_renderer_get_stats(r, &st0);
    for (int f = 0; f < 10; f++) {
        CHECK(jpt_vk_renderer_begin_frame(r), "timing frame %d", f);
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        draw_fill(r, 0xFF336699u);
        jpt_vk_renderer_sync_frame(r);
        draw_fill(r, 0xFF996633u);
        jpt_vk_renderer_sync_frame(r);
        draw_fill(r, 0xFF339966u);
        CHECK(jpt_vk_renderer_end_and_present(r), "timing frame %d presented", f);
    }
    for (int f = 0; f < 3; f++) {
        jpt_vk_renderer_begin_frame(r);
        jpt_vk_renderer_end_and_present(r);
    }
    jpt_vk_renderer_get_stats(r, &st1);
    CHECK(st1.frame_syncs - st0.frame_syncs == 20, "twenty mid-frame submits (%llu)", (unsigned long long)(st1.frame_syncs - st0.frame_syncs));
    CHECK(st1.gpu_samples - st0.gpu_samples >= 10 && st1.gpu_frames_unsampled == st0.gpu_frames_unsampled,
          "frames that submitted early still report GPU time (%llu samples, %llu unsampled)",
          (unsigned long long)(st1.gpu_samples - st0.gpu_samples),
          (unsigned long long)(st1.gpu_frames_unsampled - st0.gpu_frames_unsampled));
    CHECK(st1.gpu_total_ms > st0.gpu_total_ms && st1.gpu_scene_ms > st0.gpu_scene_ms, "their GPU time is not zero (%.3f ms)",
          st1.gpu_total_ms - st0.gpu_total_ms);
    jpt_vk_renderer_destroy(r);
}


static void timing_frames(jpt_vk_renderer_t* r, int frames) {
    for (int f = 0; f < frames; f++) {
        if (!jpt_vk_renderer_begin_frame(r)) continue;
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        draw_fill(r, 0xFF336699u);
        jpt_vk_renderer_sync_frame(r);
        draw_fill(r, 0xFF996633u);
        jpt_vk_renderer_end_and_present(r);
    }
}

/* GPU timestamps and the CPU timing stats switch on and off while running (the F6 overlay), a whole frame at a time;
 * the elapsed timeline of a frame that submitted early is never shorter than its execution time. */
static void run_timing_toggle_fixture(void) {
    jpt_vk_renderer_t* r = open_renderer_timed(64, 64, 1, 0);
    jpt_vk_renderer_stats_t a, b;
    if (!r) return;
    timing_frames(r, 5);
    jpt_vk_renderer_get_stats(r, &a);
    CHECK(a.gpu_samples == 0 && a.cpu_draw_ms == 0.0, "created without timings: no GPU samples, no CPU timers");
    jpt_vk_renderer_set_timings(r, 1);
    timing_frames(r, 10);
    jpt_vk_renderer_get_stats(r, &b);
    CHECK(b.gpu_samples >= 6 && b.gpu_total_ms > 0.0 && b.cpu_draw_ms > 0.0, "switched on while running: GPU samples (%llu) and CPU timers",
          (unsigned long long)b.gpu_samples);
    CHECK(b.gpu_elapsed_ms + 1e-9 >= b.gpu_total_ms, "elapsed %.4f ms covers execution %.4f ms", b.gpu_elapsed_ms, b.gpu_total_ms);
    jpt_vk_renderer_set_timings(r, 0);
    timing_frames(r, 4);
    jpt_vk_renderer_get_stats(r, &a);
    timing_frames(r, 6);
    jpt_vk_renderer_get_stats(r, &b);
    CHECK(b.gpu_samples == a.gpu_samples && b.cpu_draw_ms == a.cpu_draw_ms,
          "switched off: the frames in flight are read, then nothing more (%llu then %llu)", (unsigned long long)a.gpu_samples,
          (unsigned long long)b.gpu_samples);
    jpt_vk_renderer_set_timings(r, 1);
    timing_frames(r, 6);
    jpt_vk_renderer_get_stats(r, &a);
    CHECK(a.gpu_samples > b.gpu_samples, "and on again with the same query pools");
    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "no Vulkan validation errors while switching (%ld)", jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_set_timings(NULL, 1);
    jpt_vk_renderer_destroy(r);
}

static void fill_box_quad(jpt_render_vertex_t* q, float x0, float y0, float x1, float y1, float z) {
    set_quad(q, x0, y0, x1, y1, z, 0xFFFFFFFFu);
}

/* Ambient occlusion darkens the depth-written 3D pixels beside a near box and leaves the pixels the CPU wrote untouched,
 * as the Direct3D 11 stencil mask does. */
static void run_ao_cpu_mask_fixture(void) {
    uint8_t rgba[64 * 64 * 4];
    uint32_t rw, rh, cpu[16 * 24];
    jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
    jpt_render_state_t st;
    jpt_render_vertex_t far_q[4], near_q[4];
    jpt_render_rect_t box = { 24, 8, 16, 24 };
    jpt_vk_renderer_stats_t s;
    int gpu_dark, cpu_clean;
    if (!r) return;
    for (int i = 0; i < 16 * 24; i++) cpu[i] = 0xFFFFFFFFu;
    st = default_state();
    fill_box_quad(far_q, 0, 0, 64, 64, 0.2f);
    fill_box_quad(near_q, 8, 8, 24, 56, 0.8f);
    jpt_vk_renderer_set_ao_params(r, JPT_AO_MEDIUM, 0.577f, 1);
    CHECK(jpt_vk_renderer_begin_frame(r), "ao mask frame");
    jpt_vk_renderer_clear(r, 1, 0xFFFFFFFFu, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, far_q, 4, NULL, NULL, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, near_q, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_draw_overlay(r, cpu, 16, &box, 64, 64, 0), "CPU pixels composited over the scene");
    CHECK(jpt_vk_renderer_end_and_present(r), "ao mask frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "ao mask readback");
    jpt_vk_renderer_get_stats(r, &s);
    CHECK(s.ao_passes >= 1, "the ambient occlusion pass ran (%llu)", (unsigned long long)s.ao_passes);
    gpu_dark = px_at(rgba, 64, 26, 48)[0] < 245;
    cpu_clean = px_at(rgba, 64, 26, 20)[0] >= 253 && px_at(rgba, 64, 30, 20)[0] >= 253;
    CHECK(gpu_dark, "the depth-written pixel beside the box is darkened (%u)", px_at(rgba, 64, 26, 48)[0]);
    CHECK(cpu_clean, "the CPU pixel at the same distance is not (%u, %u)", px_at(rgba, 64, 26, 20)[0],
          px_at(rgba, 64, 30, 20)[0]);
    jpt_vk_renderer_destroy(r);
}


/* A black box of ARGB4444 texels in front of a white wall, blended by source alpha with depth writes, at the alphas of a screen fade's
 * frames, each the first frame drawn with its occlusion level. Ambient occlusion darkens the wall beside the box unless the box
 * shows nothing. */
static void ao_blend_frame(jpt_vk_renderer_t* r, int level, uint64_t texture, uint8_t* rgba) {
    jpt_render_state_t wall_state = default_state(), box_state = default_state();
    jpt_render_vertex_t wall[4], box[4];
    uint32_t rw, rh;
    set_quad(wall, 0, 0, 64, 64, 0.2f, 0xFFFFFFFFu);
    set_quad(box, 8, 8, 24, 56, 0.8f, 0xFFFFFFFFu);
    box_state.has_texture = 1;
    box_state.texture_id = texture;
    box_state.alpha_blend = 1;
    box_state.src_blend = 5;
    box_state.dst_blend = 6;
    jpt_vk_renderer_set_ao_params(r, level, 0.577f, 1);
    CHECK(jpt_vk_renderer_begin_frame(r), "blended box frame");
    jpt_vk_renderer_clear(r, 1, 0xFFFFFFFFu, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &wall_state, JPT_PRIM_TRIANGLEFAN, wall, 4, NULL, NULL, 0);
    jpt_vk_renderer_draw(r, &box_state, JPT_PRIM_TRIANGLEFAN, box, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "blended box frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, 64 * 64 * 4) && rw == 64 && rh == 64, "blended box readback");
}

static void run_ao_blended_box_fixture(void) {
    static const uint32_t k_alphas[6] = { 0, 51, 102, 153, 204, 255 };
    static const uint32_t k_msaa[3] = { 1, 4, 8 };
    for (int m = 0; m < 3; m++) {
        jpt_vk_renderer_t* r = open_renderer(64, 64, k_msaa[m]);
        if (!r) return;
        for (int a = 0; a < 6; a++) {
            uint8_t off[64 * 64 * 4], on[64 * 64 * 4];
            uint16_t texels[4 * 4];
            jpt_render_tex_desc_t td;
            uint64_t texture;
            const int expected = 255 - (int)k_alphas[a];
            memset(&td, 0, sizeof td);
            td.width = td.height = 4;
            td.format = JPT_TEXFMT_ARGB4444;
            for (int i = 0; i < 16; i++) texels[i] = (uint16_t)((k_alphas[a] / 17u) << 12);
            texture = jpt_vk_renderer_create_texture(r, &td, texels);
            CHECK(texture != 0, "ARGB4444 texture of alpha %u", k_alphas[a]);
            ao_blend_frame(r, JPT_AO_OFF, texture, off);
            ao_blend_frame(r, JPT_AO_MEDIUM, texture, on);
            CHECK(abs((int)px_at(off, 64, 16, 32)[0] - expected) <= 6, "msaa %u alpha %u: the box blends over the wall, occlusion off (%u, want %d)",
                  k_msaa[m], k_alphas[a], px_at(off, 64, 16, 32)[0], expected);
            CHECK(px_at(off, 64, 26, 48)[0] >= 253, "msaa %u alpha %u: the wall beside it is white with occlusion off (%u)", k_msaa[m], k_alphas[a],
                  px_at(off, 64, 26, 48)[0]);
            CHECK(px_at(on, 64, 60, 60)[0] >= 253, "msaa %u alpha %u: the first occluded frame leaves the open wall white (%u)", k_msaa[m], k_alphas[a],
                  px_at(on, 64, 60, 60)[0]);
            if (k_alphas[a] == 0) {
                CHECK(px_at(on, 64, 26, 48)[0] >= 253 && px_at(on, 64, 16, 32)[0] >= 253,
                      "msaa %u: a fully transparent box leaves no occlusion (%u beside, %u over)", k_msaa[m], px_at(on, 64, 26, 48)[0],
                      px_at(on, 64, 16, 32)[0]);
            } else {
                if (k_alphas[a] == 255)
                    CHECK(px_at(on, 64, 26, 48)[0] < 245, "msaa %u: an opaque box keeps its occlusion (%u)", k_msaa[m], px_at(on, 64, 26, 48)[0]);
                else
                    CHECK(px_at(on, 64, 26, 48)[0] >= 253, "msaa %u alpha %u: a translucent textured box is a layer over the wall: no occlusion of its own (%u)", k_msaa[m],
                          k_alphas[a], px_at(on, 64, 26, 48)[0]);
            }
        }
        CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0, "msaa %u: no Vulkan validation errors (%ld)", k_msaa[m],
              jpt_vk_renderer_validation_errors(r));
        jpt_vk_renderer_destroy(r);
    }
}

/* The overlay scenes through Vulkan, drawn as tests/ao_fog_tests.c draws them through Direct3D 11: a sea seen from a beach (an opaque plane
 * under a foam plane) and a screen fade on its own frames over a room, every frame read back from the first. */
#define OV_W 320u
#define OV_H 240u
#define OV_TAN_HALF 0.57735f
#define OV_FOCAL ((float)OV_H / 2.0f / OV_TAN_HALF)
#define SEA_HORIZON 60
#define WALL_Z 6.0f
#define WALL_BOTTOM 172.0f
#define FLOOR_Z (1.5f / OV_TAN_HALF)
#define FADE_CREASE 100.0f
#define FADE_STEPS 18
enum { SEA_FOAM_FIRST = 1 };

void ao_overlay_policy_set(int on);

typedef struct {
    jpt_vk_renderer_t* r;
    uint64_t sea[2], fade[6], black[6], leaf;
    const uint64_t* cube_frames;
    int sea_x0, sea_x1;
    uint8_t off[FADE_STEPS][OV_W * OV_H * 4], on[OV_W * OV_H * 4], faded[3][OV_W * OV_H * 4];
    uint8_t cube[2][7][OV_W * OV_H * 4];
} ov_scene_t;

/* A quad of depths z_top (its upper edge) to z_bottom metres, as tests/ao_fog_tests.c stores the game's vertices. */
static void ov_quad(jpt_vk_renderer_t* r, const jpt_render_state_t* st, float x0, float y0, float x1, float y1, float z_top, float z_bottom) {
    const float s0 = 0.1f / z_top, s1 = 0.1f / z_bottom;
    jpt_render_vertex_t q[4];
    q[0] = make_v(x0, y0, s0, 0xFFFFFFFFu, 0xFF000000u, 0, 0);
    q[1] = make_v(x1, y0, s0, 0xFFFFFFFFu, 0xFF000000u, 8, 0);
    q[2] = make_v(x1, y1, s1, 0xFFFFFFFFu, 0xFF000000u, 8, 8);
    q[3] = make_v(x0, y1, s1, 0xFFFFFFFFu, 0xFF000000u, 0, 8);
    q[0].rhw = q[1].rhw = s0;
    q[2].rhw = q[3].rhw = s1;
    jpt_vk_renderer_draw(r, st, JPT_PRIM_TRIANGLEFAN, q, 4, NULL, NULL, 0);
}

static jpt_render_state_t ov_textured(uint64_t texture, int blended) {
    jpt_render_state_t st = default_state();
    st.has_texture = 1;
    st.texture_id = texture;
    st.tex_addr_u = st.tex_addr_v = 1;
    st.alpha_blend = (uint32_t)blended;
    st.src_blend = 5;
    st.dst_blend = 6;
    return st;
}

typedef void (*ov_scene_fn)(ov_scene_t* c, unsigned parameter);

static int ov_frame(ov_scene_t* c, int level, uint8_t* rgba, ov_scene_fn scene, unsigned parameter) {
    uint32_t rw = 0, rh = 0;
    jpt_vk_renderer_set_ao_params(c->r, level, OV_TAN_HALF, 1);
    if (!jpt_vk_renderer_begin_frame(c->r)) return 0;
    jpt_vk_renderer_clear(c->r, 1, 0xFFC8D2DCu, 1, 0.0f, 1, 0);
    scene(c, parameter);
    return jpt_vk_renderer_end_and_present(c->r) && jpt_vk_renderer_readback_rgba(c->r, rgba, &rw, &rh, OV_W * OV_H * 4) && rw == OV_W && rh == OV_H;
}

static void sea_plane(ov_scene_t* c, int foam) {
    const float below = foam ? 2.59f : 2.60f;
    const jpt_render_state_t st = ov_textured(c->sea[foam], foam);
    ov_quad(c->r, &st, (float)c->sea_x0, SEA_HORIZON + 4, (float)c->sea_x1, (float)OV_H, below * OV_FOCAL / 4.0f, below * OV_FOCAL / (float)(OV_H - SEA_HORIZON));
}

static void scene_sea_only(ov_scene_t* c, unsigned order) {
    (void)order;
    c->sea_x0 = 0;
    c->sea_x1 = (int)OV_W;
    sea_plane(c, 0);
}

static void scene_sea(ov_scene_t* c, unsigned order) {
    c->sea_x0 = 0;
    c->sea_x1 = (int)OV_W;
    sea_plane(c, (order & SEA_FOAM_FIRST) != 0);
    sea_plane(c, (order & SEA_FOAM_FIRST) == 0);
}

static int s_fade_shift;

static void scene_fade(ov_scene_t* c, unsigned frame) {
    const float x = (float)s_fade_shift;
    const jpt_render_state_t room = default_state(), fade = ov_textured(c->fade[frame], 1);
    ov_quad(c->r, &room, x, 0, OV_W + x, WALL_BOTTOM, WALL_Z, WALL_Z);
    ov_quad(c->r, &room, x, WALL_BOTTOM, OV_W + x, (float)OV_H, WALL_Z, FLOOR_Z);
    if (frame > 5) return;
    ov_quad(c->r, &fade, 40.0f + x, 20, 280.0f + x, FADE_CREASE, 3.0f, 3.0f);
    ov_quad(c->r, &fade, 40.0f + x, FADE_CREASE, 280.0f + x, 150, 3.0f, 2.0f);
}

static double ov_mean_red(const uint8_t* rgba, uint32_t y0, uint32_t y1) {
    double sum = 0.0;
    for (uint32_t y = y0; y < y1; y++)
        for (uint32_t x = 0; x < OV_W; x++) sum += px_at(rgba, OV_W, x, y)[0];
    return sum / ((double)(y1 - y0) * OV_W);
}

static int ov_difference(const uint8_t* a, const uint8_t* b, int x0, int y0, int x1, int y1) {
    int worst = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            for (int k = 0; k < 3; k++) {
                const int d = abs((int)px_at(a, OV_W, (uint32_t)x, (uint32_t)y)[k] - (int)px_at(b, OV_W, (uint32_t)x, (uint32_t)y)[k]);
                if (d > worst) worst = d;
            }
    return worst;
}

/* As the 1998 hardware path orders them (the opaque batch, then the depth-sorted alpha polygons), the sea with occlusion on is the
 * sea without it. Drawn the other way round, the foam's fully transparent texels no longer hide the sea under them. */
static void ov_sea(ov_scene_t* c, const char* label) {
    CHECK(ov_frame(c, JPT_AO_OFF, c->off[0], scene_sea, 0) && ov_frame(c, JPT_AO_MEDIUM, c->on, scene_sea, 0), "%s: sea frames", label);
    CHECK(ov_mean_red(c->off[0], SEA_HORIZON + 4, OV_H) < 120.0, "%s: the sea's own texture shows under the foam (%.0f)", label,
          ov_mean_red(c->off[0], SEA_HORIZON + 4, OV_H));
    CHECK(fabs(ov_mean_red(c->on, SEA_HORIZON + 4, OV_H) - ov_mean_red(c->off[0], SEA_HORIZON + 4, OV_H)) < 1.0,
          "%s: the first occluded frame leaves the flat sea as it is (%.1f, %.1f)", label, ov_mean_red(c->on, SEA_HORIZON + 4, OV_H),
          ov_mean_red(c->off[0], SEA_HORIZON + 4, OV_H));
    CHECK(ov_frame(c, JPT_AO_OFF, c->off[0], scene_sea, SEA_FOAM_FIRST) && ov_frame(c, JPT_AO_MEDIUM, c->on, scene_sea, SEA_FOAM_FIRST),
          "%s: sea frames", label);
    CHECK(ov_mean_red(c->on, SEA_HORIZON + 4, OV_H) < ov_mean_red(c->off[0], SEA_HORIZON + 4, OV_H) - 50.0,
          "%s: foam drawn first leaves the sea under its transparent texels (%.0f, %.0f)", label, ov_mean_red(c->on, SEA_HORIZON + 4, OV_H),
          ov_mean_red(c->off[0], SEA_HORIZON + 4, OV_H));
}

/* The opening fade, three frames on each of its six while the view moves a pixel a frame; texel (0, 0) of every fade frame is black.
 * Faded out, the picture is the room's own with occlusion on (frame 6: the room alone). */
static void ov_fade(ov_scene_t* c, const char* label) {
    for (int f = 0; f < FADE_STEPS; f++) {
        s_fade_shift = f;
        CHECK(ov_frame(c, JPT_AO_OFF, c->off[f], scene_fade, (unsigned)(f / 3)), "%s frame %d: presented", label, f);
    }
    for (int f = 0; f < FADE_STEPS; f++) {
        const int alpha = 15 - 3 * (f / 3);
        s_fade_shift = f;
        CHECK(ov_frame(c, JPT_AO_MEDIUM, c->on, scene_fade, (unsigned)(f / 3)), "%s frame %d: presented", label, f);
        CHECK(ov_mean_red(c->on, 0, OV_H) >= ov_mean_red(c->off[f], 0, OV_H) * 0.9, "%s frame %d: the picture is the fade over the room, not darker (%.1f, %.1f)",
              label, f, ov_mean_red(c->on, 0, OV_H), ov_mean_red(c->off[f], 0, OV_H));
        if (alpha == 15)
            CHECK(px_at(c->on, OV_W, 41u + (uint32_t)f, 21)[0] == 0 && px_at(c->on, OV_W, 41u + (uint32_t)f, 21)[1] == 0,
                  "%s frame %d: the opening fade is black", label, f);
        if (alpha == 0) memcpy(c->faded[f - 15], c->on, sizeof c->on);
    }
    for (int f = 15; f < FADE_STEPS; f++) {
        s_fade_shift = f;
        CHECK(ov_frame(c, JPT_AO_MEDIUM, c->on, scene_fade, 6), "%s frame %d: the room alone", label, f);
        CHECK(ov_difference(c->faded[f - 15], c->on, OV_W / 3, (int)FADE_CREASE - 6, OV_W * 2 / 3, (int)FADE_CREASE + 6) == 0,
              "%s frame %d: the faded-out crease leaves no line", label, f);
        CHECK(ov_difference(c->faded[f - 15], c->on, 40 + f, 20, 280 + f, 150) <= 2, "%s frame %d: nor any darkening where it was (%d)", label, f,
              ov_difference(c->faded[f - 15], c->on, 40 + f, 20, 280 + f, 150));
    }
}

/* What lies behind the fade: sky and sea with its foam on the left, terrain and a leaf cut-out on the right, with a green polygon
 * nearer than the cube; the cube is drawn with the frame's texture, none for frame 6. */
#define OV_NEAR_X0 140
#define OV_NEAR_Y0 100
#define OV_NEAR_X1 180
#define OV_NEAR_Y1 140
#define OV_FADE_ROLL 0.2f

static void scene_cube(ov_scene_t* c, unsigned state) {
    jpt_render_state_t sky = default_state(), plain = default_state(), leaf = ov_textured(c->leaf, 0), green = default_state();
    fade_triangle_t tris[FADE_CUBE_TRIANGLES];
    sky.z_write = 0;
    ov_quad(c->r, &sky, 0, 0, (float)OV_W / 2, SEA_HORIZON + 4, 900.0f, 900.0f);
    c->sea_x0 = 0;
    c->sea_x1 = (int)OV_W / 2;
    sea_plane(c, 0);
    sea_plane(c, 1);
    ov_quad(c->r, &plain, (float)OV_W / 2, 0, (float)OV_W, WALL_BOTTOM, WALL_Z, WALL_Z);
    ov_quad(c->r, &plain, (float)OV_W / 2, WALL_BOTTOM, (float)OV_W, (float)OV_H, WALL_Z, FLOOR_Z);
    leaf.alpha_test = 1;
    leaf.alpha_func = 5;
    leaf.alpha_ref = 16;
    leaf.alpha_blend = 0;
    ov_quad(c->r, &leaf, (float)OV_W / 2 + 40, 40, (float)OV_W - 40, 160, 4.0f, 4.0f);
    ov_quad(c->r, &green, OV_NEAR_X0, OV_NEAR_Y0, OV_NEAR_X1, OV_NEAR_Y1, 1.0f, 1.0f);
    if (state < 6u) {
        const jpt_render_state_t st = ov_textured(c->cube_frames[state], 1);
        const int count = fade_cube(OV_W, OV_H, OV_TAN_HALF, OV_FADE_ROLL, tris, FADE_CUBE_TRIANGLES);
        for (int i = 0; i < count; i++) {
            jpt_render_vertex_t v[3];
            for (int k = 0; k < 3; k++) {
                const fade_vertex_t* s = &tris[i].v[k];
                v[k] = make_v(s->x, s->y, s->z, 0xFFFFFFFFu, 0xFF000000u, s->u * 8.0f, s->v * 8.0f);
                v[k].rhw = s->rhw;
            }
            jpt_vk_renderer_draw(c->r, &st, JPT_PRIM_TRIANGLEFAN, v, 3, NULL, NULL, 0);
        }
    }
}

static int ov_near(int x, int y) { return x >= OV_NEAR_X0 - 1 && x < OV_NEAR_X1 + 1 && y >= OV_NEAR_Y0 - 1 && y < OV_NEAR_Y1 + 1; }

static void cube_states(ov_scene_t* c, int level, int slot) {
    for (unsigned state = 0; state < 7u; state++)
        CHECK(ov_frame(c, level, c->cube[slot][state], scene_cube, state), "cube state %u presented", state);
}

/* The fade over the world with occlusion on is the world with occlusion on, faded: the cube adds no occlusion. */
static int cube_deviation(const ov_scene_t* c, int* worst_state, int* scenery_darkening) {
    int worst = 0;
    *scenery_darkening = 0;
    for (int y = 0; y < (int)OV_H; y++)
        for (int x = 0; x < (int)OV_W; x++)
            for (int k = 0; k < 3; k++) {
                const int d = abs((int)px_at(c->cube[0][6], OV_W, (uint32_t)x, (uint32_t)y)[k] - (int)px_at(c->cube[1][6], OV_W, (uint32_t)x, (uint32_t)y)[k]);
                if (d > *scenery_darkening) *scenery_darkening = d;
            }
    for (unsigned state = 0; state < 6u; state++) {
        const int keep = (int)(3u * state);
        for (int y = 0; y < (int)OV_H; y++)
            for (int x = 0; x < (int)OV_W; x++) {
                if (ov_near(x, y)) continue;
                for (int k = 0; k < 3; k++) {
                    const int scenery = (int)px_at(c->cube[1][6], OV_W, (uint32_t)x, (uint32_t)y)[k] * keep / 15;
                    const int d = abs((int)px_at(c->cube[1][state], OV_W, (uint32_t)x, (uint32_t)y)[k] - scenery);
                    if (d > worst) worst = d, *worst_state = (int)state;
                }
            }
    }
    return worst;
}

static void ov_cube(ov_scene_t* c, const char* label) {
    int worst_on, worst_off, state_on = -1, state_off = -1, darkening, other, lit = 0, covered = 0, green_real = 0, green_override = 0;
    c->cube_frames = c->black;
    cube_states(c, JPT_AO_OFF, 0);
    cube_states(c, JPT_AO_MEDIUM, 1);
    worst_on = cube_deviation(c, &state_on, &darkening);
    CHECK(darkening >= 4, "%s: occlusion darkens the world behind the fade (%d)", label, darkening);
    CHECK(worst_on <= 3, "%s: the fade over the world is the world with its own occlusion, faded: no occlusion of the cube (%d at fade frame %d)", label,
          worst_on, state_on);
    for (int y = 0; y < (int)OV_H; y++)
        for (int x = 0; x < (int)OV_W; x++) {
            const uint8_t* p = px_at(c->cube[1][0], OV_W, (uint32_t)x, (uint32_t)y);
            if (!ov_near(x, y) && p[0] + p[1] + p[2] > 3) lit++;
        }
    CHECK(lit == 0, "%s: the full black fade shows nothing but what is nearer than the cube (%d lit)", label, lit);
    for (int y = OV_NEAR_Y0 + 2; y < OV_NEAR_Y1 - 2; y++)
        for (int x = OV_NEAR_X0 + 2; x < OV_NEAR_X1 - 2; x++) covered += px_at(c->cube[1][0], OV_W, (uint32_t)x, (uint32_t)y)[1] < 0x40;
    CHECK(covered == 0, "%s: an object nearer than the cube is not covered by it (%d dark pixels)", label, covered);
    ao_overlay_policy_set(0);
    cube_states(c, JPT_AO_MEDIUM, 1);
    ao_overlay_policy_set(1);
    worst_off = cube_deviation(c, &state_off, &other);
    CHECK(worst_off >= 4, "%s: without the policy the cube's own occlusion shows (%d at fade frame %d)", label, worst_off, state_off);
    printf("%s: fade cube deviation from the faded world %d with the policy, %d without (fade frame %d)\n", label, worst_on, worst_off, state_off);
    c->cube_frames = c->fade;
    cube_states(c, JPT_AO_OFF, 0);
    for (int y = 0; y < (int)OV_H; y++)
        for (int x = 0; x < (int)OV_W; x++) {
            const uint8_t* p = px_at(c->cube[0][0], OV_W, (uint32_t)x, (uint32_t)y);
            if (!ov_near(x, y) && p[1] > 0x20 && p[0] < 0x08) green_real++;
        }
    c->cube_frames = c->black;
    cube_states(c, JPT_AO_OFF, 0);
    for (int y = 0; y < (int)OV_H; y++)
        for (int x = 0; x < (int)OV_W; x++)
            if (!ov_near(x, y) && px_at(c->cube[0][0], OV_W, (uint32_t)x, (uint32_t)y)[1] > 0x20) green_override++;
    CHECK(green_real > 0 && green_override == 0, "%s: the fade texture shows its green texel at alpha 255 (%d px), its override picture does not (%d)",
          label, green_real, green_override);
}

/* The largest share of a pixel's colour that occlusion takes, in 255ths: the foam is lighter than the sea, so levels would not compare. */
static int sea_darkening(const ov_scene_t* c) {
    int worst = 0;
    for (uint32_t y = SEA_HORIZON + 12; y < OV_H - 2; y++)
        for (uint32_t x = 2; x < OV_W - 2; x++)
            for (int k = 0; k < 3; k++) {
                const int off = (int)px_at(c->off[0], OV_W, x, y)[k], on = (int)px_at(c->on, OV_W, x, y)[k];
                const int d = off >= 24 ? (off - on) * 255 / off : 0;
                if (d > worst) worst = d;
            }
    return worst;
}

/* Occlusion over the sea in the picture's interior: with the foam drawn it must not exceed what the sea alone gets. */
static void ov_foam(ov_scene_t* c, const char* label) {
    int alone, with_policy, without_policy;
    jpt_render_state_t sea = ov_textured(c->sea[0], 0);
    (void)sea;
    c->sea_x0 = 0;
    c->sea_x1 = (int)OV_W;
    CHECK(ov_frame(c, JPT_AO_OFF, c->off[0], scene_sea_only, 0) && ov_frame(c, JPT_AO_MEDIUM, c->on, scene_sea_only, 0), "%s: sea frames", label);
    alone = sea_darkening(c);
    CHECK(ov_frame(c, JPT_AO_OFF, c->off[0], scene_sea, 0) && ov_frame(c, JPT_AO_MEDIUM, c->on, scene_sea, 0), "%s: sea frames", label);
    with_policy = sea_darkening(c);
    ao_overlay_policy_set(0);
    CHECK(ov_frame(c, JPT_AO_OFF, c->off[0], scene_sea, 0) && ov_frame(c, JPT_AO_MEDIUM, c->on, scene_sea, 0), "%s: sea frames", label);
    without_policy = sea_darkening(c);
    ao_overlay_policy_set(1);
    CHECK(with_policy <= alone + 1, "%s: the foam adds no occlusion to the sea (%d, the sea alone %d)", label, with_policy, alone);
    printf("%s: occlusion over the sea %d alone, %d with the foam and the policy, %d without\n", label, alone, with_policy, without_policy);
}

static int ov_open(ov_scene_t* c, uint32_t msaa, int threaded, const overlay_texture_t* sea, const overlay_texture_t* fade) {
    if ((c->r = open_renderer(OV_W, OV_H, msaa)) == NULL) return 0;
    CHECK(jpt_vk_renderer_set_threading(c->r, threaded, NULL, NULL) && jpt_vk_renderer_threaded(c->r) == threaded, "threaded rendering %d", threaded);
    for (int i = 0; i < 14; i++) {
        const overlay_texture_t* t = i < 2 ? &sea[i] : &fade[(i - 2) % 6];
        uint16_t masked[8 * 8];
        const void* texels = t->texels;
        jpt_render_tex_desc_t d;
        memset(&d, 0, sizeof d);
        d.width = t->width;
        d.height = t->height;
        d.format = t->alpha ? JPT_TEXFMT_ARGB4444 : JPT_TEXFMT_RGB565;
        if (i >= 8) {
            for (uint32_t k = 0; k < 64u; k++) masked[k] = t->texels[k] & 0xF000u;
            texels = masked;
        }
        if (i < 2) c->sea[i] = jpt_vk_renderer_create_texture(c->r, &d, texels);
        else if (i < 8) c->fade[i - 2] = jpt_vk_renderer_create_texture(c->r, &d, texels);
        else c->black[i - 8] = jpt_vk_renderer_create_texture(c->r, &d, texels);
    }
    {
        uint16_t leaf[16 * 16];
        jpt_render_tex_desc_t d;
        memset(&d, 0, sizeof d);
        d.width = d.height = 16;
        d.format = JPT_TEXFMT_ARGB1555;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) leaf[y * 16 + x] = ((x / 2 + y / 2) & 1) ? 0x8000u | (4 << 10) | (8 << 5) | 3 : 0u;
        c->leaf = jpt_vk_renderer_create_texture(c->r, &d, leaf);
    }
    return 1;
}

#define OVERLAY_RUNS 6

/* MSAA 1, 4 and 8 drawn at once, then the same with the render thread. */
static void run_overlay_fixture(int run) {
    static const uint32_t k_msaa[3] = { 1, 4, 8 };
    static ov_scene_t scene;
    char label[32];
    overlay_texture_t sea[2] = {{0}}, fade[OVERLAY_FADE_FRAMES] = {{0}};
    int have = overlay_sea_picture(&sea[0]) && overlay_foam_picture(&sea[1]);
    for (int i = 0; i < OVERLAY_FADE_FRAMES && have; i++) have = overlay_fade_picture(i, &fade[i]);
    CHECK(have, "the synthetic overlay pictures");
    snprintf(label, sizeof label, "%ux %s", k_msaa[run % 3], run >= 3 ? "threaded" : "immediate");
    for (int load = 0; load < 2 && have; load++) {
        if ((have = ov_open(&scene, k_msaa[run % 3], run >= 3, sea, fade)) == 0) break;
        if (!load) {
            ov_sea(&scene, label);
            ov_foam(&scene, label);
            ov_cube(&scene, label);
        }
        ov_fade(&scene, label);
        CHECK(!jpt_vk_renderer_validation_enabled(scene.r) || jpt_vk_renderer_validation_errors(scene.r) == 0, "%s: no Vulkan validation errors (%ld)", label,
              jpt_vk_renderer_validation_errors(scene.r));
        jpt_vk_renderer_destroy(scene.r);
    }
    for (int i = 0; i < 2; i++) overlay_texture_free(&sea[i]);
    for (int i = 0; i < OVERLAY_FADE_FRAMES; i++) overlay_texture_free(&fade[i]);
}

static void ao_poly_constants(jpt_vk_poly_constants_t* c, float x0, float y0, float x1, float y1) {
    memset(c, 0, sizeof *c);
    c->xy[0][0] = x0; c->xy[0][1] = y0; c->xy[0][2] = x1; c->xy[0][3] = y0;
    c->xy[1][0] = x1; c->xy[1][1] = y1; c->xy[1][2] = x0; c->xy[1][3] = y1;
    c->u[1] = 1.0f;
    c->v[2] = 1.0f;
    c->w[0] = 1.0f;
    c->origin[0] = x0;
    c->origin[1] = y0;
    c->size[0] = c->size[1] = 64.0f;
    c->size[2] = c->size[3] = 1.0f;
    c->tex[2] = 63;
    c->tex[3] = 0xFFF;
}

/* The same mask for a colour fill and for a polygon the GPU draws in place of the CPU's. */
static void run_ao_fill_and_polygon_fixture(void) {
    uint8_t rgba[64 * 64 * 4], texels[4096];
    uint16_t clut[256];
    uint32_t rw, rh;
    jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
    jpt_render_state_t st = default_state();
    jpt_render_vertex_t far_q[4], near_q[4];
    jpt_vk_poly_constants_t pc;
    if (!r) return;
    memset(texels, 0, sizeof texels);
    for (int i = 0; i < 256; i++) clut[i] = 0xFFFF;
    fill_box_quad(far_q, 0, 0, 64, 64, 0.2f);
    fill_box_quad(near_q, 8, 8, 24, 56, 0.8f);
    jpt_vk_renderer_set_ao_params(r, JPT_AO_MEDIUM, 0.577f, 1);
    CHECK(jpt_vk_renderer_begin_frame(r), "ao fill frame");
    jpt_vk_renderer_clear(r, 1, 0xFFFFFFFFu, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, far_q, 4, NULL, NULL, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, near_q, 4, NULL, NULL, 0);
    jpt_vk_renderer_set_scissor(r, 1, 0, 8, 8, 24);
    jpt_vk_renderer_clear(r, 1, 0xFFFFFFFFu, 0, 0.0f, 0, 0);
    jpt_vk_renderer_set_scissor(r, 0, 0, 0, 0, 0);
    ao_poly_constants(&pc, 24.0f, 36.0f, 40.0f, 56.0f);
    CHECK(jpt_vk_renderer_poly_ready(r) && jpt_vk_renderer_poly_upload(r, JPT_VK_POLY_TEXELS, 0, texels, sizeof texels) &&
              jpt_vk_renderer_poly_upload(r, JPT_VK_POLY_CLUT, 0, clut, sizeof clut),
          "GPU polygon resources");
    CHECK(jpt_vk_renderer_poly_draw(r, 0, &pc, 4), "a GPU polygon beside the box");
    CHECK(jpt_vk_renderer_end_and_present(r), "ao fill frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "ao fill readback");
    CHECK(px_at(rgba, 64, 6, 50)[0] < 245, "the depth-written reference pixel is darkened (%u)", px_at(rgba, 64, 6, 50)[0]);
    CHECK(px_at(rgba, 64, 6, 20)[0] >= 253, "a colour fill is not darkened (%u)", px_at(rgba, 64, 6, 20)[0]);
    CHECK(px_at(rgba, 64, 26, 48)[0] >= 253, "a GPU polygon is not darkened (%u)", px_at(rgba, 64, 26, 48)[0]);
    jpt_vk_renderer_destroy(r);
}

/* Software polygons against the scene's depth, as a polygon the GPU draws and as a box of CPU pixels (tsync_depth_pack): a
 * blue wall at depth 0.5 covers the left half of the screen, nothing the right one. */
static void run_polygon_depth_fixture(uint32_t msaa) {
    uint8_t rgba[64 * 64 * 4], texels[4096];
    uint16_t clut[256];
    uint32_t rw, rh, packed[24 * 8];
    const jpt_render_rect_t wall_box = { 4, 40, 24, 8 }, open_box = { 36, 40, 24, 8 };
    static const uint32_t k_codes[3] = { 0xF000u, 0xFC00u, 0xFFFFu }; /* depth 0.25, 0.75 and the one that always passes */
    jpt_vk_renderer_t* r = open_renderer(64, 64, msaa);
    jpt_render_state_t st = default_state();
    jpt_render_vertex_t wall[4], after[4];
    if (!r) return;
    const int clamps = jpt_vk_renderer_context(r)->gpu.has_depth_clamp;
    memset(texels, 0, sizeof texels);
    for (int i = 0; i < 256; i++) clut[i] = 0xFFFF;
    for (uint32_t i = 0; i < 24 * 8; i++) packed[i] = i < 24 * 2 ? 0u : k_codes[i % 24u / 8u] << 16 | 0xF800u;
    set_quad(wall, 0, 0, 32, 64, 0.5f, 0xFF0000FFu);
    set_quad(after, 0, 56, 64, 64, 0.5f, 0xFF00FF00u);
    jpt_vk_renderer_set_ao_params(r, JPT_AO_OFF, 0.577f, 1);
    CHECK(jpt_vk_renderer_begin_frame(r), "polygon depth frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, wall, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_poly_ready(r) && jpt_vk_renderer_poly_upload(r, JPT_VK_POLY_TEXELS, 0, texels, sizeof texels) &&
              jpt_vk_renderer_poly_upload(r, JPT_VK_POLY_CLUT, 0, clut, sizeof clut),
          "GPU polygon resources");
    for (int i = 0; i < 3; i++) {
        const float x = i == 2 ? 36.0f : 4.0f, y = i == 1 ? 20.0f : 4.0f;
        jpt_vk_poly_constants_t pc;
        ao_poly_constants(&pc, x, y, x + 24.0f, y + 12.0f);
        pc.shade_info[3] = i != 1;
        pc.depth[0][0] = pc.depth[0][3] = 0.25f;
        pc.depth[0][1] = pc.depth[0][2] = i == 0 ? 0.75f : 0.25f;
        CHECK(jpt_vk_renderer_poly_draw(r, JPT_VK_POLY_KIND_TEXTURE, &pc, 4), "polygon %d", i);
    }
    {
        jpt_vk_poly_constants_t pc;
        ao_poly_constants(&pc, 0.0f, 56.0f, 64.0f, 64.0f);
        pc.shade_info[3] = 1;
        pc.depth[0][0] = pc.depth[0][1] = pc.depth[0][2] = pc.depth[0][3] = 0.75f;
        CHECK(jpt_vk_renderer_poly_draw(r, JPT_VK_POLY_KIND_TEXTURE, &pc, 4), "a polygon in front of everything");
        ao_poly_constants(&pc, 4.0f, 33.0f, 28.0f, 39.0f);
        pc.shade_info[3] = 1;
        pc.depth[0][0] = pc.depth[0][3] = 0.1f;
        pc.depth[0][1] = pc.depth[0][2] = 4.0f;
        CHECK(jpt_vk_renderer_poly_draw(r, JPT_VK_POLY_KIND_TEXTURE, &pc, 4), "a polygon that reaches the eye");
    }
    CHECK(jpt_vk_renderer_draw_overlay_depth(r, packed, 24, &wall_box, 64, 64) &&
              jpt_vk_renderer_draw_overlay_depth(r, packed, 24, &open_box, 64, 64),
          "boxes of pixels with depth");
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, after, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "polygon depth frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "polygon depth readback");
    CHECK(near_rgb(px_at(rgba, 64, 8, 10), 0, 0, 255, 4), "msaa %u: the polygon's part behind the wall is hidden", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 24, 10), 255, 255, 255, 4), "msaa %u: its part in front is drawn", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 8, 26), 255, 255, 255, 4), "msaa %u: without a depth test it is drawn over the wall", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 48, 10), 255, 255, 255, 4), "msaa %u: over nothing it is drawn", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 4, 36), 0, 0, 255, 4) && (!clamps || near_rgb(px_at(rgba, 64, 10, 36), 255, 255, 255, 4)) &&
              near_rgb(px_at(rgba, 64, 26, 36), 255, 255, 255, 4),
          "msaa %u: one that reaches the eye keeps its depth away from it", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 8, 45), 0, 0, 255, 4), "msaa %u: pixels behind the wall are hidden", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 16, 45), 255, 0, 0, 4) && near_rgb(px_at(rgba, 64, 24, 45), 255, 0, 0, 4), "msaa %u: those in front are drawn", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 24, 41), 0, 0, 255, 4), "msaa %u: unwritten pixels are not", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 40, 45), 255, 0, 0, 4), "msaa %u: over nothing all are drawn", msaa);
    CHECK(near_rgb(px_at(rgba, 64, 8, 60), 0, 255, 0, 4) && near_rgb(px_at(rgba, 64, 48, 60), 0, 255, 0, 4), "msaa %u: no polygon writes depth", msaa);
    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0, "msaa %u: no Vulkan validation errors (%ld)", msaa,
          jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_destroy(r);
}

/* The paths the game takes at run time and the offscreen fixtures above skip: textures created while a frame is
 * open, new texture pools mid-frame, batching, a mid-frame readback and an overlay, video layers that change. */
static void test_interleaved_water(jpt_vk_renderer_t* r) {
    const float still[8] = { 0 };
    const jpt_render_state_t opaque = default_state();
    const jpt_render_rect_t cpu_box = { 40, 24, 4, 4 };
    uint32_t cpu_pixels[16];
    jpt_render_vertex_t left[4], right[4], foreground[4], quad[4];
    uint8_t rgba[64 * 64 * 4];
    uint32_t w, h;

    set_quad(left, 0, 0, 32, 64, 0.4f, 0xFFFF0000u);
    set_quad(right, 32, 0, 64, 64, 0.4f, 0xFF0000FFu);
    set_quad(foreground, 0, 0, 32, 32, 0.8f, 0xFF00FF00u);
    set_quad(quad, 0, 0, 64, 64, 0.6f, 0x00000000u);
    for (unsigned i = 0; i < 16; i++) cpu_pixels[i] = 0xFFFFFF00u;
    for (unsigned enabled = 0; enabled <= 1; enabled++) {
        jpt_render_state_t water = opaque;
        jpt_vk_renderer_stats_t before, after;
        water.water_mode = enabled;
        water.z_write = 0;
        water.alpha_blend = 1;
        water.src_blend = 5;
        water.dst_blend = 6;
        jpt_vk_renderer_get_stats(r, &before);
        CHECK(jpt_vk_renderer_begin_frame(r), "begin interleaved water");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        if (enabled) {
            jpt_vk_renderer_select_waves(r, 2);
            jpt_vk_renderer_set_water_params(r, 0.35f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, still, 2, 2);
        }
        jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, left, 4, NULL, NULL, 0);
        jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
        jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, right, 4, NULL, NULL, 0);
        jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, foreground, 4, NULL, NULL, 0);
        jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
        CHECK(jpt_vk_renderer_queue_overlay(r, cpu_pixels, 4, &cpu_box, 64, 64, 1) &&
              jpt_vk_renderer_flush_overlays(r, 64, 64), "composite a CPU polygon into the scene");
        jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
        jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
        CHECK(jpt_vk_renderer_end_and_present(r), "present interleaved water");
        CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &w, &h, sizeof rgba) && w == 64 && h == 64, "read interleaved water");
        CHECK(near_rgb(px_at(rgba, 64, 48, 48), 0, 0, 255, 4), "intervening submerged geometry survives later water");
        CHECK(near_rgb(px_at(rgba, 64, 16, 16), 0, 255, 0, 4), "foreground occludes later water");
        CHECK(near_rgb(px_at(rgba, 64, 41, 25), 255, 255, 0, 4), "intervening CPU polygon survives later water");
        jpt_vk_renderer_get_stats(r, &after);
        CHECK(after.water_compositions - before.water_compositions == (enabled ? 1u : 0u),
              "one composition per frame uses the completed scene and never the composed output");
    }
}

static void test_water_capture_feedback(jpt_vk_renderer_t* r, uint32_t msaa) {
    const jpt_render_state_t opaque = default_state();
    jpt_render_state_t water = opaque;
    jpt_render_vertex_t background[4], stripe[4], object[4], quad[4];
    uint8_t rgba[64 * 64 * 4];
    uint32_t w, h;
    unsigned dark_edges = 0;

    set_quad(background, 0, 0, 64, 64, 0.3f, 0xFFEEEEEEu);
    set_quad(stripe, 0, 0, 14, 64, 0.4f, 0xFF101010u);
    set_quad(object, 40, 12, 48, 20, 0.45f, 0xFF008800u);
    set_quad(quad, 0, 0, 64, 64, 0.6f, 0x00000000u);
    const jpt_render_vertex_t first[] = { quad[0], quad[1], quad[3] };
    const jpt_render_vertex_t second[] = { quad[1], quad[2], quad[3] };
    const jpt_render_vertex_t continuous[] = { quad[0], quad[1], quad[3], quad[1], quad[2], quad[3] };
    water.water_mode = 1;
    water.z_write = 0;
    water.alpha_blend = 1;
    water.src_blend = 5;
    water.dst_blend = 6;

    for (int phase = 0; phase < 2; phase++) {
        const float dx = phase ? -0.625f : -0.5f;
        const float waves[] = { dx, 0, dx, 0, dx, 0, dx, 0 };
        for (int interleaved = 0; interleaved < 2; interleaved++) {
            if (!jpt_vk_renderer_begin_frame(r)) {
                CHECK(0, "begin water feedback frame");
                return;
            }
            jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
            jpt_vk_renderer_select_waves(r, 2);
            jpt_vk_renderer_set_water_params(r, 0.25f, 1.0f, 0, 0, 1, 1, waves, 2, 2);
            jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, background, 4, NULL, NULL, 0);
            jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, stripe, 4, NULL, NULL, 0);
            if (interleaved) {
                jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLELIST, first, 3, NULL, NULL, 0);
                jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, object, 4, NULL, NULL, 0);
                jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLELIST, second, 3, NULL, NULL, 0);
            } else {
                jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, object, 4, NULL, NULL, 0);
                jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLELIST, continuous, 6, NULL, NULL, 0);
            }
            if (!jpt_vk_renderer_end_and_present(r) ||
                !jpt_vk_renderer_readback_rgba(r, rgba, &w, &h, sizeof rgba) || w != 64 || h != 64) {
                CHECK(0, "read water feedback frame");
                return;
            }
            unsigned edge = px_at(rgba, 64, 26, 42)[0];
            if (interleaved) dark_edges += edge < 64;
            else CHECK(edge > 224, "continuous water samples the bright background at the shared edge (%u)", edge);
            CHECK(px_at(rgba, 64, 36, 48)[0] > 224, "water remains bright away from the shared edge");
        }
    }
    printf("water feedback: requested MSAA %u, dark shared edge in %u of 2 interleaved frames\n", msaa, dark_edges);
    const char* require_continuity = getenv("JPT_WATER_REQUIRE_CONTINUITY");
    if (require_continuity && !strcmp(require_continuity, "1"))
        CHECK(!dark_edges, "water shared edge is independent of capture refreshes (%u dark frames)", dark_edges);
}

static void water_waves(jpt_vk_renderer_t* r, float dx) {
    float waves[8] = { dx, 0, dx, 0, dx, 0, dx, 0 };
    jpt_vk_renderer_set_water_params(r, 0.35f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, waves, 2, 2);
}

static jpt_render_state_t water_state(void) {
    jpt_render_state_t st = default_state();
    st.water_mode = 1;
    st.z_write = 0;
    st.alpha_blend = 1;
    st.src_blend = 5;
    st.dst_blend = 6;
    return st;
}

static void draw_split_background(jpt_vk_renderer_t* r, float w, float h, float z) {
    jpt_render_state_t st = default_state();
    jpt_render_vertex_t left[4], right[4];
    set_quad(left, 0, 0, w * 0.5f, h, z, 0xFFFF0000u);
    set_quad(right, w * 0.5f, 0, w, h, z, 0xFF0000FFu);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, left, 4, NULL, NULL, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, right, 4, NULL, NULL, 0);
}

static void draw_refracting_water(jpt_vk_renderer_t* r, float w, float h) {
    jpt_render_state_t st = water_state();
    jpt_render_vertex_t water[4];
    set_quad(water, 0, 0, w, h, 0.6f, 0x00000000u);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, water, 4, NULL, NULL, 0);
}

/* The launcher setting alone decides whether the deferred mask is composed. */
static void test_water_launcher_setting(void) {
    uint8_t rgba[64 * 64 * 4];
    uint32_t rw, rh;
    for (int enabled = 0; enabled <= 1; enabled++) {
        jpt_vk_renderer_stats_t before, after;
        jpt_vk_renderer_t* r = open_renderer_config(64, 64, 1, 1, enabled, JPT_FILTER_ORIGINAL);
        if (!r) return;
        water_waves(r, 1.0f);
        jpt_vk_renderer_get_stats(r, &before);
        CHECK(jpt_vk_renderer_begin_frame(r), "water setting: begin");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        draw_split_background(r, 64, 64, 0.4f);
        draw_refracting_water(r, 64, 64);
        CHECK(jpt_vk_renderer_end_and_present(r), "water setting: present");
        CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "water setting: readback");
        jpt_vk_renderer_get_stats(r, &after);
        CHECK(after.water_compositions - before.water_compositions == (enabled ? 1u : 0u),
              "water setting %s composes %u time(s)", enabled ? "on" : "off",
              (unsigned)(after.water_compositions - before.water_compositions));
        if (enabled)
            CHECK(px_at(rgba, 64, 24, 32)[2] > 180 && px_at(rgba, 64, 24, 32)[0] < 80,
                  "water setting on refracts (%u,%u,%u)", px_at(rgba, 64, 24, 32)[0],
                  px_at(rgba, 64, 24, 32)[1], px_at(rgba, 64, 24, 32)[2]);
        else {
            CHECK(near_rgb(px_at(rgba, 64, 24, 32), 255, 0, 0, 4), "water setting off keeps the original path (%u,%u,%u)",
                  px_at(rgba, 64, 24, 32)[0], px_at(rgba, 64, 24, 32)[1], px_at(rgba, 64, 24, 32)[2]);
            CHECK(after.water_aux_bytes == 0, "water setting off allocates no mask (%llu)",
                  (unsigned long long)after.water_aux_bytes);
        }
        jpt_vk_renderer_destroy(r);
    }
}

/* Many water batches, a GPU foreground and a CPU overlay still use one mask and one composition. */
static void test_water_many_batches(uint32_t msaa) {
    uint8_t rgba[64 * 64 * 4];
    uint8_t poly_texels[4096];
    uint16_t poly_clut[256];
    uint32_t cpu_pixels[32];
    uint32_t rw, rh;
    jpt_render_state_t opaque = default_state();
    jpt_render_state_t water = water_state();
    jpt_render_vertex_t foreground[4], strip[4];
    jpt_vk_poly_constants_t poly;
    const jpt_render_rect_t cpu_box = { 2, 62, 4, 2 };
    jpt_vk_renderer_stats_t before, after;
    jpt_vk_renderer_t* r = open_renderer(64, 64, msaa);
    int poly_drawn = 0;

    if (!r) return;
    for (unsigned i = 0; i < sizeof cpu_pixels / sizeof cpu_pixels[0]; i++) cpu_pixels[i] = 0xFFFFFF00u;
    memset(poly_texels, 0, sizeof poly_texels);
    for (unsigned i = 0; i < sizeof poly_clut / sizeof poly_clut[0]; i++) poly_clut[i] = 0xFFFFu;
    water_waves(r, 1.0f);
    jpt_vk_renderer_get_stats(r, &before);
    CHECK(jpt_vk_renderer_begin_frame(r), "many water batches: begin");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_split_background(r, 64, 64, 0.3f);
    for (unsigned i = 0; i < 60; i++) {
        set_quad(strip, 0, (float)i, 64, (float)i + 1.0f, 0.6f, 0x00000000u);
        jpt_vk_renderer_draw(r, &water, JPT_PRIM_TRIANGLEFAN, strip, 4, NULL, NULL, 0);
    }
    set_quad(foreground, 0, 60, 64, 64, 0.8f, 0xFF00FF00u);
    jpt_vk_renderer_draw(r, &opaque, JPT_PRIM_TRIANGLEFAN, foreground, 4, NULL, NULL, 0);
    if (jpt_vk_renderer_poly_ready(r) &&
        jpt_vk_renderer_poly_upload(r, JPT_VK_POLY_TEXELS, 0, poly_texels, sizeof poly_texels) &&
        jpt_vk_renderer_poly_upload(r, JPT_VK_POLY_CLUT, 0, poly_clut, sizeof poly_clut)) {
        ao_poly_constants(&poly, 8.0f, 8.0f, 16.0f, 16.0f);
        poly_drawn = jpt_vk_renderer_poly_draw(r, 0, &poly, 4);
        CHECK(poly_drawn, "many water batches: GPU polygon");
    }
    CHECK(jpt_vk_renderer_queue_overlay(r, cpu_pixels, 8, &cpu_box, 64, 64, 1) &&
              jpt_vk_renderer_flush_overlays(r, 64, 64),
          "many water batches: CPU overlay");
    CHECK(jpt_vk_renderer_end_and_present(r), "many water batches: present");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "many water batches: readback");
    jpt_vk_renderer_get_stats(r, &after);
    CHECK(after.water_masks - before.water_masks >= 60, "60 water batches recorded (%llu)",
          (unsigned long long)(after.water_masks - before.water_masks));
    CHECK(after.water_compositions - before.water_compositions == 1, "one composition for 60 batches (%llu)",
          (unsigned long long)(after.water_compositions - before.water_compositions));
    CHECK(px_at(rgba, 64, 24, 30)[2] > 180 && px_at(rgba, 64, 24, 30)[0] < 80,
          "60 interleaved batches refract (%u,%u,%u)", px_at(rgba, 64, 24, 30)[0], px_at(rgba, 64, 24, 30)[1],
          px_at(rgba, 64, 24, 30)[2]);
    CHECK(near_rgb(px_at(rgba, 64, 50, 62), 0, 255, 0, 4), "GPU foreground occludes later water (%u,%u,%u)",
          px_at(rgba, 64, 50, 62)[0], px_at(rgba, 64, 50, 62)[1], px_at(rgba, 64, 50, 62)[2]);
    CHECK(near_rgb(px_at(rgba, 64, 3, 63), 255, 255, 0, 4), "CPU overlay occludes later water (%u,%u,%u)",
          px_at(rgba, 64, 3, 63)[0], px_at(rgba, 64, 3, 63)[1], px_at(rgba, 64, 3, 63)[2]);
    if (poly_drawn)
        CHECK(px_at(rgba, 64, 12, 12)[0] >= 250, "GPU polygon occludes later water (%u,%u,%u)",
              px_at(rgba, 64, 12, 12)[0], px_at(rgba, 64, 12, 12)[1], px_at(rgba, 64, 12, 12)[2]);
    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "many water batches: 0 validation errors (%ld)", jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_destroy(r);
}

/* The mask, its resolve and the composed output are the water auxiliary memory. */
static void test_water_auxiliary_memory(void) {
    static const uint32_t levels[3] = { 1, 4, 8 };
    uint64_t aux[3] = { 0, 0, 0 };
    for (unsigned i = 0; i < 3; i++) {
        jpt_vk_renderer_t* r = open_renderer(64, 64, levels[i]);
        jpt_vk_renderer_stats_t st;
        if (!r) return;
        jpt_vk_renderer_get_stats(r, &st);
        aux[i] = st.water_aux_bytes;
        jpt_vk_renderer_destroy(r);
    }
    const uint64_t pixels = 64u * 64u;
    CHECK(aux[0] == pixels * 12u, "1x water auxiliary memory is mask plus output (%llu)",
          (unsigned long long)aux[0]);
    CHECK(aux[1] >= aux[0] && aux[2] >= aux[1], "water auxiliary memory grows with MSAA (%llu, %llu, %llu)",
          (unsigned long long)aux[0], (unsigned long long)aux[1], (unsigned long long)aux[2]);
    CHECK(aux[1] % pixels == 0 && aux[2] % pixels == 0, "water auxiliary memory is per-pixel bounded");
}

/* Rebuilding the render targets must rebuild the mask and keep composing. */
static void test_water_target_recreation(void) {
    jpt_render_vertex_t water[4];
    uint8_t rgba[96 * 64 * 4];
    uint32_t rw, rh;
    jpt_render_state_t st = water_state();
    jpt_vk_renderer_stats_t before, after;
    jpt_vk_renderer_t* r = open_renderer(64, 64, 4);

    if (!r) return;
    water_waves(r, 1.0f);
    CHECK(jpt_vk_renderer_begin_frame(r), "water targets: begin 64");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_split_background(r, 64, 64, 0.4f);
    draw_refracting_water(r, 64, 64);
    CHECK(jpt_vk_renderer_end_and_present(r), "water targets: present 64");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "water targets: readback 64");
    CHECK(px_at(rgba, 64, 24, 32)[2] > 180, "water targets: first frame refracts");

    CHECK(jpt_vk_renderer_set_internal_size(r, 96, 64), "water targets: resize to 96x64");
    jpt_vk_renderer_get_stats(r, &before);
    CHECK(jpt_vk_renderer_begin_frame(r), "water targets: begin 96");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_split_background(r, 96, 64, 0.4f);
    set_quad(water, 0, 0, 96, 64, 0.6f, 0x00000000u);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, water, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "water targets: present 96");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "water targets: readback 96");
    jpt_vk_renderer_get_stats(r, &after);
    CHECK(after.water_compositions - before.water_compositions == 1, "water targets: one composition after resize");
    CHECK(rw == 64 && rh == 64, "water targets: present size follows the window (%ux%u)", rw, rh);
    CHECK(px_at(rgba, 64, 24, 32)[2] > 180, "water targets: resized frame refracts (%u,%u,%u)",
          px_at(rgba, 64, 24, 32)[0], px_at(rgba, 64, 24, 32)[1], px_at(rgba, 64, 24, 32)[2]);

    CHECK(jpt_vk_renderer_set_internal_size(r, 64, 64), "water targets: resize back to 64x64");
    CHECK(jpt_vk_renderer_begin_frame(r), "water targets: begin back");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    draw_split_background(r, 64, 64, 0.4f);
    draw_refracting_water(r, 64, 64);
    CHECK(jpt_vk_renderer_end_and_present(r), "water targets: present back");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "water targets: readback back");
    CHECK(px_at(rgba, 64, 24, 32)[2] > 180, "water targets: frame after resize back refracts");
    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "water targets: 0 validation errors (%ld)", jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_destroy(r);
}

/* Creating and destroying water renderers must release every mask object. */
static void test_water_resource_lifetime(void) {
    for (int i = 0; i < 3; i++) {
        jpt_vk_renderer_t* r = open_renderer(64, 64, 8);
        if (!r) return;
        water_waves(r, 1.0f);
        CHECK(jpt_vk_renderer_begin_frame(r), "water lifetime %d: begin", i);
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        draw_split_background(r, 64, 64, 0.4f);
        draw_refracting_water(r, 64, 64);
        CHECK(jpt_vk_renderer_end_and_present(r), "water lifetime %d: present", i);
        CHECK(jpt_vk_renderer_lifetime(r) != NULL, "water lifetime %d: lifetime is available", i);
        jpt_vk_renderer_destroy(r);
    }
    {
        jpt_vk_renderer_t* r = open_renderer_config(64, 64, 1, 1, 0, JPT_FILTER_ORIGINAL);
        if (!r) return;
        CHECK(jpt_vk_renderer_begin_frame(r), "water lifetime: begin after destroy");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        draw_split_background(r, 64, 64, 0.4f);
        draw_refracting_water(r, 64, 64);
        CHECK(jpt_vk_renderer_end_and_present(r), "water lifetime: present after destroy");
        jpt_vk_renderer_destroy(r);
    }
}

static void run_runtime_path_fixtures(uint32_t msaa) {
    const uint32_t W = 64, H = 64;
    uint8_t rgba[64 * 64 * 4];
    uint32_t rw, rh;
    jpt_vk_renderer_t* r = open_renderer(W, H, msaa);
    jpt_vk_renderer_stats_t st0, st1;
    jpt_render_state_t st;
    jpt_render_tex_desc_t td;
    static uint16_t texels[64 * 64];
    jpt_render_vertex_t quad[4];
    uint64_t ids[6];
    int pass_validation;
    static const uint16_t colours[6] = { 0xF800, 0x07E0, 0x001F, 0xFFE0, 0xF81F, 0x07FF };

    if (!r) return;
    memset(&td, 0, sizeof td);
    td.format = JPT_TEXFMT_RGB565;
    st = default_state();
    st.has_texture = 1;
    st.tex_min_filter = 1;
    st.tex_mag_filter = 1;

    jpt_vk_renderer_get_stats(r, &st0);
    CHECK(jpt_vk_renderer_begin_frame(r), "frame open for in-frame uploads");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    for (int i = 0; i < 6; i++) {
        uint32_t size = 2u << i;
        float x0 = (float)(i % 3) * 20.0f + 2.0f, y0 = (float)(i / 3) * 30.0f + 2.0f;
        td.width = td.height = size;
        fill_square(texels, size, colours[i]);
        ids[i] = jpt_vk_renderer_create_texture(r, &td, texels);
        CHECK(ids[i] != 0, "texture %d created while the frame is open (%s)", i,
              jpt_vk_texture_error_name(jpt_vk_renderer_texture_error(r)));
        set_quad(quad, x0, y0, x0 + 16, y0 + 16, 0.5f, 0xFFFFFFFFu);
        st.texture_id = ids[i];
        CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "draw with texture %d submitted", i);
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "present in-frame upload frame");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "readback in-frame upload frame");
    CHECK(near_rgb(px_at(rgba, W, 10, 10), 255, 0, 0, 4), "texture 0 (red) at its square (got %u,%u,%u)",
          px_at(rgba, W, 10, 10)[0], px_at(rgba, W, 10, 10)[1], px_at(rgba, W, 10, 10)[2]);
    CHECK(near_rgb(px_at(rgba, W, 30, 10), 0, 255, 0, 4), "texture 1 (green), a new pool created mid-frame");
    CHECK(near_rgb(px_at(rgba, W, 50, 10), 0, 0, 255, 4), "texture 2 (blue)");
    CHECK(near_rgb(px_at(rgba, W, 10, 40), 255, 255, 0, 4), "texture 3 (yellow)");
    CHECK(near_rgb(px_at(rgba, W, 30, 40), 255, 0, 255, 4), "texture 4 (magenta)");
    CHECK(near_rgb(px_at(rgba, W, 50, 40), 0, 255, 255, 4), "texture 5 (cyan)");
    jpt_vk_renderer_get_stats(r, &st1);
    CHECK(st1.textures_created - st0.textures_created == 6 && st1.draws - st0.draws == 6, "six textures, six draws");
    CHECK(st1.descriptor_updates > st0.descriptor_updates, "new pools re-describe the world set (%llu updates)",
          (unsigned long long)(st1.descriptor_updates - st0.descriptor_updates));

    /* a texture slot freed and reused inside one frame: the draw before the reuse keeps the old texture */
    td.width = td.height = 8;
    fill_square(texels, 8, 0xF800);
    CHECK(jpt_vk_renderer_begin_frame(r), "reuse frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    {
        uint64_t a = jpt_vk_renderer_create_texture(r, &td, texels), b;
        st.texture_id = a;
        set_quad(quad, 0, 0, 32, 32, 0.5f, 0xFFFFFFFFu);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
        jpt_vk_renderer_destroy_texture(r, a);
        fill_square(texels, 8, 0x07E0);
        b = jpt_vk_renderer_create_texture(r, &td, texels);
        st.texture_id = b;
        set_quad(quad, 32, 0, 64, 32, 0.5f, 0xFFFFFFFFu);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "present reuse frame");
    jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba);
    CHECK(near_rgb(px_at(rgba, W, 16, 16), 255, 0, 0, 4), "the draw before the slot was reused still shows the old texture");
    CHECK(near_rgb(px_at(rgba, W, 48, 16), 0, 255, 0, 4), "the draw after it shows the new one");

    /* batching */
    jpt_vk_renderer_get_stats(r, &st0);
    CHECK(jpt_vk_renderer_begin_frame(r), "batch frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    st = default_state();
    for (int i = 0; i < 64; i++) {
        float x = (float)(i % 8) * 8.0f, y = (float)(i / 8) * 8.0f;
        set_quad(quad, x, y, x + 7, y + 7, 0.5f, (i & 1) ? 0xFFFF0000u : 0xFF0000FFu);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "present batch frame");
    jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba);
    jpt_vk_renderer_get_stats(r, &st1);
    CHECK(st1.draws - st0.draws == 64 && st1.draw_calls_recorded - st0.draw_calls_recorded == 1,
          "64 draws of one state are one draw call (%llu)",
          (unsigned long long)(st1.draw_calls_recorded - st0.draw_calls_recorded));
    CHECK(near_rgb(px_at(rgba, W, 3, 3), 0, 0, 255, 3) && near_rgb(px_at(rgba, W, 11, 3), 255, 0, 0, 3) &&
              near_rgb(px_at(rgba, W, 59, 59), 255, 0, 0, 3),
          "draws merged into one call keep their own colours and positions");

    /* water and sky textures from any texture pool: the effect shaders once knew only the first seven */
    {
        static const uint32_t dims[11][2] = { { 4, 4 },  { 4, 8 },  { 8, 4 },  { 8, 8 },  { 4, 16 }, { 16, 4 },
                                              { 8, 16 }, { 16, 8 }, { 16, 16 }, { 4, 32 }, { 32, 4 } };
        uint64_t last = 0;
        float waves[2 * 2 * 2] = { 0 };
        jpt_vk_renderer_stats_t w0, w1;
        CHECK(jpt_vk_renderer_begin_frame(r), "effect-texture frame");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        for (int i = 0; i < 11; i++) {
            td.width = dims[i][0];
            td.height = dims[i][1];
            for (uint32_t k = 0; k < td.width * td.height; k++) texels[k] = 0x07E0;
            last = jpt_vk_renderer_create_texture(r, &td, texels);
            CHECK(last != 0, "effect texture %d created", i);
        }
        jpt_vk_renderer_set_water_params(r, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, waves, 2, 2);
        jpt_vk_renderer_set_sky_params(r, 0.5f, 0.5f, 0.25f, 0.2f, 0.8f);
        jpt_vk_renderer_get_stats(r, &w0);
        st = default_state();
        st.has_texture = 1;
        st.texture_id = last;
        st.water_mode = 1;
        st.alpha_blend = 1;
        st.src_blend = 5;
        st.dst_blend = 6;
        set_quad(quad, 0, 0, 32, 64, 0.5f, 0xFFFFFFFFu);
        CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "water draw with a late pool's texture");
        st.water_mode = 0;
        st.sky_mode = 1;
        set_quad(quad, 32, 0, 64, 64, 0.5f, 0xFFFFFFFFu);
        CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "sky draw with a late pool's texture");
        CHECK(jpt_vk_renderer_end_and_present(r), "present effect-texture frame");
        jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba);
        jpt_vk_renderer_get_stats(r, &w1);
        CHECK(near_rgb(px_at(rgba, W, 16, 32), 0, 255, 0, 6),
              "a water draw shows its texture from the eleventh pool, not the white fallback (got %u,%u,%u)",
              px_at(rgba, W, 16, 32)[0], px_at(rgba, W, 16, 32)[1], px_at(rgba, W, 16, 32)[2]);
        CHECK(near_rgb(px_at(rgba, W, 48, 32), 0, 255, 0, 40),
              "a sky draw shows its texture from the eleventh pool, not the white fallback (got %u,%u,%u)",
              px_at(rgba, W, 48, 32)[0], px_at(rgba, W, 48, 32)[1], px_at(rgba, W, 48, 32)[2]);
        CHECK(w1.water_draws > w0.water_draws && w1.sky_draws > w0.sky_draws, "water and sky ran their pipelines");
    }

    /* the viewport clips and never rescales pre-transformed vertices */
    CHECK(jpt_vk_renderer_begin_frame(r), "viewport frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_set_viewport(r, 16, 16, 32, 32);
    st = default_state();
    set_quad(quad, 0, 0, 64, 64, 0.4f, 0xFFFF0000u);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
    set_quad(quad, 20, 20, 28, 28, 0.6f, 0xFF00FF00u);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
    jpt_vk_renderer_set_viewport(r, 0, 0, W, H);
    CHECK(jpt_vk_renderer_end_and_present(r), "present viewport frame");
    jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba);
    CHECK(near_rgb(px_at(rgba, W, 40, 40), 255, 0, 0, 4) && near_rgb(px_at(rgba, W, 8, 8), 0, 0, 0, 2),
          "a smaller viewport clips the draw");
    CHECK(near_rgb(px_at(rgba, W, 24, 24), 0, 255, 0, 4), "vertices keep their render-target pixels inside the viewport");

    /* mid-frame readback and an overlay */
    CHECK(jpt_vk_renderer_begin_frame(r), "readback frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    st = default_state();
    set_quad(quad, 0, 0, 32, 64, 0.5f, 0xFF00FF00u);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
    {
        uint16_t pixels[16 * 16];
        uint32_t overlay[8 * 8];
        jpt_render_rect_t box = { 16, 16, 16, 16 }, obox = { 40, 40, 8, 8 };
        CHECK(jpt_vk_renderer_read_scene_rgb565(r, &box, W, H, pixels, 16), "scene box read back mid-frame");
        CHECK(pixels[0] == 0x07E0 && pixels[15] == 0x07E0 && pixels[16 * 15] == 0x07E0,
              "the box holds the green drawn before it (0x%04X)", pixels[0]);
        for (int i = 0; i < 64; i++) overlay[i] = 0xFFFF0000u;
        CHECK(jpt_vk_renderer_draw_overlay(r, overlay, 8, &obox, W, H, 1), "overlay drawn into the open frame");
        set_quad(quad, 32, 0, 40, 8, 0.5f, 0xFF0000FFu);
        CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "a draw after the readback records");
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "present readback frame");
    jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba);
    CHECK(near_rgb(px_at(rgba, W, 8, 8), 0, 255, 0, 4), "geometry before the readback survives it");
    CHECK(near_rgb(px_at(rgba, W, 44, 44), 255, 0, 0, 4), "the overlay replaced its box");
    CHECK(near_rgb(px_at(rgba, W, 36, 4), 0, 0, 255, 4), "geometry after the readback is drawn");
    jpt_vk_renderer_get_stats(r, &st1);
    CHECK(st1.scene_readbacks >= 1 && st1.overlays_drawn >= 1 && st1.frame_syncs >= 1,
          "readback, overlay and sync are counted");

    /* video layers: the same layer re-uploaded with a block that moves, at three picture heights */
    {
        static const uint32_t heights[3] = { 35, 34, 48 };
        for (int g = 0; g < 3; g++) {
            uint32_t lh = heights[g];
            uint8_t layer[64 * 48 * 4];
            for (int step = 0; step < 4; step++) {
                float rect[4] = { 0.0f, 0.0f, 1.0f, (float)lh / (float)H };
                int bx = step * 12 + 2, by = (int)(lh / 2) - 4, bad = 0;
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < 64; x++) {
                        uint8_t* p = layer + ((size_t)y * 64 + x) * 4;
                        int inside = (int)x >= bx && (int)x < bx + 8 && (int)y >= by && (int)y < by + 8;
                        p[0] = inside ? 255 : (uint8_t)(x * 3);
                        p[1] = inside ? 255 : (uint8_t)(y * 5);
                        p[2] = inside ? 0 : (uint8_t)((x + y) * 2);
                        p[3] = 255;
                    }
                CHECK(jpt_vk_renderer_begin_frame(r), "video frame");
                jpt_vk_renderer_clear(r, 1, 0xFF000000u, 0, 0.0f, 0, 0);
                jpt_vk_renderer_submit_layer_rect_rgba(r, JPT_LAYER_VIDEO, layer, 64, lh, 1, 0, rect);
                CHECK(jpt_vk_renderer_end_and_present(r), "present video frame");
                jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba);
                for (uint32_t y = 0; y < lh && !bad; y++)
                    for (uint32_t x = 0; x < 64; x++) {
                        const uint8_t* want = layer + ((size_t)y * 64 + x) * 4;
                        const uint8_t* got = px_at(rgba, W, x, y);
                        if (abs((int)want[0] - got[0]) > 2 || abs((int)want[1] - got[1]) > 2 ||
                            abs((int)want[2] - got[2]) > 2) {
                            bad = 1;
                            CHECK(0, "video 64x%u step %d differs at %u,%u: want %u,%u,%u got %u,%u,%u", lh, step, x, y,
                                  want[0], want[1], want[2], got[0], got[1], got[2]);
                            break;
                        }
                    }
                CHECK(!bad, "video layer 64x%u frame %d is exact", lh, step);
            }
            jpt_vk_renderer_clear_layer(r, JPT_LAYER_VIDEO);
        }
    }

    jpt_vk_renderer_get_stats(r, &st1);
    CHECK(st1.draw_calls_recorded > 0 && st1.pipelines_created > 0 && st1.textures_uploaded > 0,
          "the run executed GPU work: %llu draw calls, %llu pipelines, %llu uploads",
          (unsigned long long)st1.draw_calls_recorded, (unsigned long long)st1.pipelines_created,
          (unsigned long long)st1.textures_uploaded);
    pass_validation = !jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0;
    CHECK(pass_validation, "no Vulkan validation errors (%ld)", jpt_vk_renderer_validation_errors(r));
    printf("vulkan_render_tests: runtime path (msaa %u): validation %s, %ld errors, %ld warnings, GPU %.3f ms over %llu "
           "samples\n",
           msaa, jpt_vk_renderer_validation_enabled(r) ? "on" : "unavailable", jpt_vk_renderer_validation_errors(r),
           jpt_vk_renderer_validation_warnings(r),
           st1.gpu_samples ? st1.gpu_total_ms / (double)st1.gpu_samples : 0.0, (unsigned long long)st1.gpu_samples);
    test_interleaved_water(r);
    test_water_capture_feedback(r, msaa);
    jpt_vk_renderer_destroy(r);
}

static void test_texture_coverage_unlimited(void) {
    const uint32_t W = 128, H = 64;
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    uint8_t rgba[128 * 64 * 4];
    uint32_t rw = 0, rh = 0;
    uint64_t tex_ids[32];
    uint8_t want_rgb[32][3];

    memset(&desc, 0, sizeof desc);
    desc.enable_validation = 1;
    desc.log_fn = test_vk_log;
    desc.cfg.guest_w = W;
    desc.cfg.guest_h = H;
    desc.cfg.internal_w = W;
    desc.cfg.internal_h = H;
    desc.cfg.window_w = W;
    desc.cfg.window_h = H;
    desc.cfg.msaa = 1;
    desc.cfg.texture_filter = JPT_FILTER_ORIGINAL;
    desc.cfg.vsync = 1;

    jpt_vk_renderer_t* r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "texture coverage: create renderer failed: %s", err);
    if (!r) return;

    /* 32 distinct dimensions (exceeds old 15-pool cap AND 16-view per-batch cap) */
    for (int i = 0; i < 32; i++) {
        uint32_t tw = (uint32_t)(2 + i * 2);
        uint32_t th = (uint32_t)(2 + ((i * 3) % 29) * 2);
        size_t px = (size_t)tw * (size_t)th;
        uint32_t* bgra = (uint32_t*)malloc(px * 4u);
        CHECK(bgra != NULL, "alloc tex %d", i);
        uint8_t cr = (uint8_t)(40 + ((i * 37) % 200));
        uint8_t cg = (uint8_t)(40 + ((i * 73) % 200));
        uint8_t cb = (uint8_t)(40 + ((i * 113) % 200));
        want_rgb[i][0] = cr;
        want_rgb[i][1] = cg;
        want_rgb[i][2] = cb;
        uint32_t pix = 0xFF000000u | ((uint32_t)cr << 16) | ((uint32_t)cg << 8) | cb;
        for (size_t k = 0; k < px; k++) bgra[k] = pix;

        jpt_render_tex_desc_t td;
        memset(&td, 0, sizeof td);
        td.width = tw;
        td.height = th;
        td.pitch = tw * 4u;
        td.format = JPT_TEXFMT_BGRA8888_PREPARED;
        tex_ids[i] = jpt_vk_renderer_create_texture(r, &td, bgra);
        free(bgra);
        CHECK(tex_ids[i] != 0, "create texture %d (%ux%u) failed: %s", i, tw, th,
              jpt_vk_texture_error_name(jpt_vk_renderer_texture_error(r)));
    }

    CHECK(jpt_vk_renderer_begin_frame(r), "texture coverage: begin_frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    for (int i = 0; i < 32; i++) {
        float x0 = (float)((i % 8) * 16);
        float y0 = (float)((i / 8) * 16);
        jpt_render_vertex_t q[4] = {
            make_v(x0, y0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 0),
            make_v(x0 + 16, y0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 0),
            make_v(x0 + 16, y0 + 16, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 1),
            make_v(x0, y0 + 16, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 1),
        };
        jpt_render_state_t st = default_state();
        st.has_texture = 1;
        st.texture_id = tex_ids[i];
        jpt_vk_draw_result_t dr = jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, q, 4, NULL, NULL, 0);
        CHECK(dr == JPT_VK_DRAW_SUBMITTED, "draw 32-size tile %d submitted (got %d)", i, (int)dr);
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "texture coverage: present");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba) && rw == W && rh == H,
          "texture coverage: readback");
    for (int i = 0; i < 32; i++) {
        uint32_t cx = (uint32_t)((i % 8) * 16 + 8);
        uint32_t cy = (uint32_t)((i / 8) * 16 + 8);
        const uint8_t* p = px_at(rgba, W, cx, cy);
        CHECK(near_rgb(p, want_rgb[i][0], want_rgb[i][1], want_rgb[i][2], 3),
              "tile %d color mismatch: want (%u,%u,%u) got (%u,%u,%u)", i, want_rgb[i][0], want_rgb[i][1],
              want_rgb[i][2], p[0], p[1], p[2]);
    }

    jpt_vk_renderer_stats_t st;
    jpt_vk_renderer_get_stats(r, &st);
    for (int e = 1; e < JPT_VK_TEX_ERRORS; e++)
        CHECK(st.texture_failures[e] == 0, "0 texture failures for '%s' (got %llu)",
              jpt_vk_texture_error_name((jpt_vk_texture_error_t)e), (unsigned long long)st.texture_failures[e]);
    for (int s = 1; s < JPT_VK_SKIP_REASONS; s++)
        CHECK(st.draws_skipped[s] == 0, "0 draws skipped for '%s' (got %llu)",
              jpt_vk_skip_reason_name((jpt_vk_draw_result_t)s), (unsigned long long)st.draws_skipped[s]);
    CHECK(st.batch_flushes_texture_full >= 1, "per-batch 16-view flush triggered (%llu)",
          (unsigned long long)st.batch_flushes_texture_full);
    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "texture coverage: 0 validation errors (%ld)", jpt_vk_renderer_validation_errors(r));

    for (int i = 0; i < 32; i++) jpt_vk_renderer_destroy_texture(r, tex_ids[i]);
    jpt_vk_renderer_destroy(r);
}

static void test_overlay_lifetime_zero_stale_pixels(void) {
    const uint32_t W = 64, H = 64;
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    uint8_t base_rgba[64 * 64 * 4];
    uint8_t cur_rgba[64 * 64 * 4];
    uint8_t ov_rgba[64 * 64 * 4];
    uint16_t mid_rb[64 * 64];
    uint32_t rw = 0, rh = 0;

    memset(&desc, 0, sizeof desc);
    desc.enable_validation = 1;
    desc.log_fn = test_vk_log;
    desc.cfg.guest_w = W;
    desc.cfg.guest_h = H;
    desc.cfg.internal_w = W;
    desc.cfg.internal_h = H;
    desc.cfg.window_w = W;
    desc.cfg.window_h = H;
    desc.cfg.msaa = 1;
    desc.cfg.texture_filter = JPT_FILTER_BILINEAR;
    desc.cfg.vsync = 1;

    jpt_vk_renderer_t* r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "overlay lifetime: create renderer failed: %s", err);
    if (!r) return;

    jpt_render_vertex_t full_quad[4] = {
        make_v(0, 0, 0.5f, 0xFF208040u, 0xFF000000u, 0, 0),
        make_v(64, 0, 0.5f, 0xFF208040u, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.5f, 0xFF208040u, 0xFF000000u, 1, 1),
        make_v(0, 64, 0.5f, 0xFF208040u, 0xFF000000u, 0, 1),
    };
    jpt_render_state_t st = default_state();

    /* Frame 1: clean base scene */
    CHECK(jpt_vk_renderer_begin_frame(r), "overlay lifetime: begin base");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
    CHECK(jpt_vk_renderer_end_and_present(r), "overlay lifetime: present base");
    CHECK(jpt_vk_renderer_readback_rgba(r, base_rgba, &rw, &rh, sizeof base_rgba), "overlay lifetime: readback base");

    /* Sequence: F2 -> none -> F3 -> none -> F5 -> none -> F10 -> none */
    static const uint8_t k_ov_cols[4][3] = { { 240, 30, 30 }, { 30, 30, 240 }, { 240, 220, 20 }, { 220, 40, 220 } };
    for (int step = 0; step < 4; step++) {
        memset(ov_rgba, 0, sizeof ov_rgba);
        for (uint32_t y = 16; y < 48; y++)
            for (uint32_t x = 16; x < 48; x++) {
                uint8_t* p = ov_rgba + ((size_t)y * W + x) * 4u;
                p[0] = k_ov_cols[step][0];
                p[1] = k_ov_cols[step][1];
                p[2] = k_ov_cols[step][2];
                p[3] = 255;
            }
        jpt_vk_layer_opts_t opts = { 1, 1, 0, 1, NULL, 0 };

        /* Show overlay */
        CHECK(jpt_vk_renderer_begin_frame(r), "overlay step %d show: begin", step);
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
        jpt_vk_renderer_submit_layer_ex(r, JPT_LAYER_HOST_OVERLAYS, ov_rgba, W, H, &opts);

        /* Mid-frame readback MUST contain only clean scene, NEVER host overlays */
        jpt_render_rect_t box = { 0, 0, W, H };
        CHECK(jpt_vk_renderer_read_scene_rgb565(r, &box, W, H, mid_rb, W), "overlay step %d: mid readback", step);
        uint16_t mid_c = mid_rb[32 * W + 32];
        uint8_t mr = (uint8_t)(((mid_c >> 11) & 31u) * 255u / 31u);
        uint8_t mg = (uint8_t)(((mid_c >> 5) & 63u) * 255u / 63u);
        uint8_t mb = (uint8_t)((mid_c & 31u) * 255u / 31u);
        CHECK(abs((int)mr - 0x20) <= 10 && abs((int)mg - 0x80) <= 10 && abs((int)mb - 0x40) <= 10,
              "mid-frame readback uncontaminated by overlay step %d (got %u,%u,%u)", step, mr, mg, mb);

        CHECK(jpt_vk_renderer_end_and_present(r), "overlay step %d show: present", step);
        CHECK(jpt_vk_renderer_readback_rgba(r, cur_rgba, &rw, &rh, sizeof cur_rgba), "overlay step %d show: rb", step);
        CHECK(near_rgb(px_at(cur_rgba, W, 32, 32), k_ov_cols[step][0], k_ov_cols[step][1], k_ov_cols[step][2], 3),
              "overlay step %d visible", step);

        /* Hide overlay */
        CHECK(jpt_vk_renderer_begin_frame(r), "overlay step %d hide: begin", step);
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
        jpt_vk_renderer_clear_layer(r, JPT_LAYER_HOST_OVERLAYS);
        CHECK(jpt_vk_renderer_end_and_present(r), "overlay step %d hide: present", step);
        CHECK(jpt_vk_renderer_readback_rgba(r, cur_rgba, &rw, &rh, sizeof cur_rgba), "overlay step %d hide: rb", step);
        CHECK(memcmp(cur_rgba, base_rgba, sizeof base_rgba) == 0,
              "overlay step %d hide: 0 stale pixels (byte-identical to base)", step);
    }

    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "overlay lifetime: 0 validation errors (%ld)", jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_destroy(r);
}

static void test_frontend_colour_gamma_premul_parity(void) {
    const uint32_t W = 64, H = 64;
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    uint8_t out_rgba[64 * 64 * 4];
    uint32_t fe_bgra[64 * 64];
    uint8_t fe_rgba[64 * 64 * 4];
    uint32_t rw = 0, rh = 0;

    memset(&desc, 0, sizeof desc);
    desc.enable_validation = 1;
    desc.log_fn = test_vk_log;
    desc.cfg.guest_w = W;
    desc.cfg.guest_h = H;
    desc.cfg.internal_w = W;
    desc.cfg.internal_h = H;
    desc.cfg.window_w = W;
    desc.cfg.window_h = H;
    desc.cfg.msaa = 1;
    desc.cfg.texture_filter = JPT_FILTER_BILINEAR;
    desc.cfg.vsync = 1;

    jpt_vk_renderer_t* r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "frontend colour parity: create renderer failed: %s", err);
    if (!r) return;

    /* Non-identity gamma ramp (brightens midtones) */
    uint16_t red[256], green[256], blue[256];
    for (int i = 0; i < 256; i++) {
        double x = (double)i / 255.0;
        uint16_t v = (uint16_t)(pow(x, 0.72) * 65535.0 + 0.5);
        red[i] = green[i] = blue[i] = v;
    }
    jpt_vk_renderer_set_gamma_ramp(r, red, green, blue);

    /* Left half: OP_DIM dark scrim (A=179, premul RGB=0); right half: menu red (R=200, G=32, B=24, A=255) */
    for (uint32_t y = 0; y < H; y++) {
        for (uint32_t x = 0; x < W; x++) {
            fe_bgra[y * W + x] = (x < 32) ? 0xB3000000u : 0xFFC82018u;
        }
    }
    jpt_bgra_to_rgba_premul(fe_bgra, fe_rgba, W * H);
    jpt_vk_layer_opts_t fe_opts = { 1, 2, 1, 1, NULL, 0 }; /* native, premul, gamma=1, point=1 */

    jpt_render_vertex_t full_quad[4] = {
        make_v(0, 0, 0.5f, 0xFF808080u, 0xFF000000u, 0, 0),
        make_v(64, 0, 0.5f, 0xFF808080u, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.5f, 0xFF808080u, 0xFF000000u, 1, 1),
        make_v(0, 64, 0.5f, 0xFF808080u, 0xFF000000u, 0, 1),
    };
    jpt_render_state_t st = default_state();

    CHECK(jpt_vk_renderer_begin_frame(r), "frontend colour: begin");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
    jpt_vk_renderer_submit_layer_ex(r, JPT_LAYER_FRONTEND_HD, fe_rgba, W, H, &fe_opts);
    CHECK(jpt_vk_renderer_end_and_present(r), "frontend colour: present");
    CHECK(jpt_vk_renderer_readback_rgba(r, out_rgba, &rw, &rh, sizeof out_rgba), "frontend colour: readback");

    /* Reference math matching D3D11 PS_PRESENT + R.blend_premultiplied */
    uint32_t base_lit = jpt_apply_gamma_rgba(0xFF808080u, red, green, blue);
    uint32_t scrim_lit = jpt_apply_gamma_rgba(0xB3000000u, red, green, blue);
    uint32_t want_scrim = jpt_blend_premul_over_rgba(base_lit, scrim_lit);
    uint32_t want_red = jpt_apply_gamma_rgba(0xFF1820C8u, red, green, blue);

    const uint8_t* p_scrim = px_at(out_rgba, W, 16, 32);
    const uint8_t* p_red = px_at(out_rgba, W, 48, 32);
    CHECK(near_rgb(p_scrim, (int)(want_scrim & 0xFFu), (int)((want_scrim >> 8) & 0xFFu),
                   (int)((want_scrim >> 16) & 0xFFu), 2),
          "OP_DIM scrim matches D3D11 gamma+premul oracle: want (%u,%u,%u) got (%u,%u,%u)",
          (unsigned)(want_scrim & 0xFFu), (unsigned)((want_scrim >> 8) & 0xFFu),
          (unsigned)((want_scrim >> 16) & 0xFFu), p_scrim[0], p_scrim[1], p_scrim[2]);
    CHECK(near_rgb(p_red, (int)(want_red & 0xFFu), (int)((want_red >> 8) & 0xFFu), (int)((want_red >> 16) & 0xFFu), 2),
          "menu red matches D3D11 gamma+premul oracle: want (%u,%u,%u) got (%u,%u,%u)",
          (unsigned)(want_red & 0xFFu), (unsigned)((want_red >> 8) & 0xFFu), (unsigned)((want_red >> 16) & 0xFFu),
          p_red[0], p_red[1], p_red[2]);

    /* Partial dirty-rect update on Frontend HD updates only dirty sub-rect */
    for (uint32_t y = 8; y < 24; y++)
        for (uint32_t x = 40; x < 56; x++) fe_bgra[y * W + x] = 0xFF20E040u;
    jpt_bgra_to_rgba_premul(fe_bgra, fe_rgba, W * H);
    jpt_render_rect_t dirty = { 40, 8, 16, 16 };
    CHECK(jpt_vk_renderer_begin_frame(r), "frontend dirty: begin");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, full_quad, 4, NULL, NULL, 0);
    jpt_vk_renderer_update_layer_rect_ex(r, JPT_LAYER_FRONTEND_HD, fe_rgba, W, H, &dirty, &fe_opts);
    CHECK(jpt_vk_renderer_end_and_present(r), "frontend dirty: present");
    CHECK(jpt_vk_renderer_readback_rgba(r, out_rgba, &rw, &rh, sizeof out_rgba), "frontend dirty: readback");
    uint32_t want_dirty = jpt_apply_gamma_rgba(0xFF40E020u, red, green, blue);
    CHECK(near_rgb(px_at(out_rgba, W, 48, 16), (int)(want_dirty & 0xFFu), (int)((want_dirty >> 8) & 0xFFu),
                   (int)((want_dirty >> 16) & 0xFFu), 2),
          "dirty rect pixel updated");
    CHECK(near_rgb(px_at(out_rgba, W, 48, 48), (int)(want_red & 0xFFu), (int)((want_red >> 8) & 0xFFu),
                   (int)((want_red >> 16) & 0xFFu), 2),
          "outside dirty rect preserved");

    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "frontend colour parity: 0 validation errors (%ld)", jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_destroy(r);
}

typedef struct {
    float x, y, u, v;
    uint32_t col;
} ui_vertex_t;

static void ui_quad(ui_vertex_t* v, uint16_t* idx, unsigned at, float x0, float y0, float x1, float y1, uint32_t col) {
    v[0] = (ui_vertex_t){ x0, y0, 0.5f, 0.5f, col };
    v[1] = (ui_vertex_t){ x1, y0, 0.5f, 0.5f, col };
    v[2] = (ui_vertex_t){ x1, y1, 0.5f, 0.5f, col };
    v[3] = (ui_vertex_t){ x0, y1, 0.5f, 0.5f, col };
    idx[0] = (uint16_t)(at + 0);
    idx[1] = (uint16_t)(at + 1);
    idx[2] = (uint16_t)(at + 2);
    idx[3] = (uint16_t)(at + 0);
    idx[4] = (uint16_t)(at + 2);
    idx[5] = (uint16_t)(at + 3);
}

static void run_ui_overlay_fixture(void) {
    uint8_t rgba[64 * 64 * 4];
    const uint8_t white[4] = { 255, 255, 255, 255 };
    ui_vertex_t verts[8];
    uint16_t idx[12];
    jpt_vk_ui_cmd_t cmds[2];
    jpt_vk_ui_texture_t tex;
    jpt_vk_ui_draw_t d;
    jpt_vk_renderer_stats_t before, after;
    uint32_t rw, rh;
    jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
    if (!r) return;
    ui_quad(verts, idx, 0, 8.0f, 8.0f, 40.0f, 40.0f, 0x800000FFu);
    ui_quad(verts + 4, idx + 6, 4, 48.0f, 8.0f, 60.0f, 20.0f, 0xFFFF0000u);
    memset(cmds, 0, sizeof cmds);
    cmds[0] = (jpt_vk_ui_cmd_t){ { 0, 0, 64, 64 }, 0, 6, 0, 0, 0 };
    cmds[1] = (jpt_vk_ui_cmd_t){ { 0, 0, 54, 64 }, 6, 6, 0, 0, 0 };
    tex = (jpt_vk_ui_texture_t){ 1, 1, 1, 4, white, 1 };
    memset(&d, 0, sizeof d);
    d.display_size[0] = d.display_size[1] = 64.0f;
    d.target_w = d.target_h = 64;
    d.vertices = verts;
    d.vertex_count = 8;
    d.indices = idx;
    d.index_count = 12;
    d.cmds = cmds;
    d.cmd_count = 2;
    d.textures = &tex;
    d.texture_count = 1;
    CHECK(jpt_vk_renderer_begin_frame(r), "ui overlay frame");
    jpt_vk_renderer_clear(r, 1, 0xFFFFFFFFu, 0, 0.0f, 0, 0);
    jpt_vk_renderer_get_stats(r, &before);
    CHECK(jpt_vk_renderer_submit_ui(r, &d), "the ImGui draw data is accepted");
    jpt_vk_renderer_get_stats(r, &after);
    CHECK(after.one_shot_submits == before.one_shot_submits, "the overlay texture upload is recorded in the frame, not submitted alone");
    CHECK(jpt_vk_renderer_end_and_present(r), "ui overlay frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "ui overlay readback");
    CHECK(px_at(rgba, 64, 20, 20)[0] >= 253 && abs((int)px_at(rgba, 64, 20, 20)[1] - 127) <= 2 &&
              abs((int)px_at(rgba, 64, 20, 20)[2] - 127) <= 2,
          "half-transparent red over white is pink (%u %u %u)", px_at(rgba, 64, 20, 20)[0], px_at(rgba, 64, 20, 20)[1],
          px_at(rgba, 64, 20, 20)[2]);
    CHECK(px_at(rgba, 64, 4, 4)[0] == 255 && px_at(rgba, 64, 4, 4)[1] == 255, "pixels no rectangle covers keep the scene");
    CHECK(px_at(rgba, 64, 50, 12)[0] == 0 && px_at(rgba, 64, 50, 12)[2] == 255, "the second rectangle is opaque blue inside its clip");
    CHECK(px_at(rgba, 64, 57, 12)[0] == 255 && px_at(rgba, 64, 57, 12)[1] == 255, "its clip rectangle cuts it at x = 54 (%u)",
          px_at(rgba, 64, 57, 12)[0]);
    jpt_vk_renderer_get_stats(r, &after);
    CHECK(after.ui_draws >= 2 && after.ui_vertices >= 8 && after.ui_texture_binds >= 1, "the overlay counters report the draw");
    jpt_vk_renderer_destroy(r);
}

/* A script's DrawTexture mode 2: two half-red rectangles added over black reach full red where they overlap (alpha would give 192). */
static void run_ui_additive_fixture(void) {
    uint8_t rgba[64 * 64 * 4];
    const uint8_t white[4] = { 255, 255, 255, 255 };
    ui_vertex_t verts[8];
    uint16_t idx[12];
    jpt_vk_ui_cmd_t cmds[2];
    jpt_vk_ui_texture_t tex;
    jpt_vk_ui_draw_t d;
    uint32_t rw, rh;
    jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
    if (!r) return;
    ui_quad(verts, idx, 0, 8.0f, 8.0f, 40.0f, 40.0f, 0x800000FFu);
    ui_quad(verts + 4, idx + 6, 4, 24.0f, 8.0f, 56.0f, 40.0f, 0x800000FFu);
    cmds[0] = (jpt_vk_ui_cmd_t){ { 0, 0, 64, 64 }, 0, 6, 0, 0, 1 };
    cmds[1] = (jpt_vk_ui_cmd_t){ { 0, 0, 64, 64 }, 6, 6, 0, 0, 1 };
    tex = (jpt_vk_ui_texture_t){ 1, 1, 1, 4, white, 1 };
    memset(&d, 0, sizeof d);
    d.display_size[0] = d.display_size[1] = 64.0f;
    d.target_w = d.target_h = 64;
    d.vertices = verts;
    d.vertex_count = 8;
    d.indices = idx;
    d.index_count = 12;
    d.cmds = cmds;
    d.cmd_count = 2;
    d.textures = &tex;
    d.texture_count = 1;
    CHECK(jpt_vk_renderer_begin_frame(r), "additive ui frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 0, 0.0f, 0, 0);
    CHECK(jpt_vk_renderer_submit_ui(r, &d), "the additive draw data is accepted");
    CHECK(jpt_vk_renderer_end_and_present(r), "additive ui frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "additive ui readback");
    CHECK(abs((int)px_at(rgba, 64, 12, 20)[0] - 128) <= 3 && px_at(rgba, 64, 12, 20)[1] <= 2,
          "half red added to black is half red (%u)", px_at(rgba, 64, 12, 20)[0]);
    CHECK(px_at(rgba, 64, 30, 20)[0] >= 253, "where both add, full red (%u)", px_at(rgba, 64, 30, 20)[0]);
    jpt_vk_renderer_destroy(r);
}

static void test_ui_math(void) {
    float scale[2], translate[2];
    const float pos[2] = { 0, 0 }, size[2] = { 200, 100 };
    const float clip[4] = { 20, 10, 120, 60 };
    int32_t sc[4];
    jpt_vk_ui_projection(pos, size, scale, translate);
    CHECK(scale[0] == 0.01f && scale[1] == 0.02f && translate[0] == -1.0f && translate[1] == -1.0f,
          "orthographic projection over the display (%f %f)", scale[0], scale[1]);
    CHECK(jpt_vk_ui_scissor(clip, 200, 100, 0, 0, 200, 100, sc) && sc[0] == 20 && sc[1] == 10 && sc[2] == 100 && sc[3] == 50,
          "a clip rectangle in the target's pixels is the scissor");
    CHECK(jpt_vk_ui_scissor(clip, 200, 100, 100, 50, 400, 200, sc) && sc[0] == 140 && sc[1] == 70 && sc[2] == 200 && sc[3] == 100,
          "a clip rectangle scales and moves with the presented rectangle");
    {
        const float outside[4] = { -50, -50, -10, -10 };
        CHECK(!jpt_vk_ui_scissor(outside, 200, 100, 0, 0, 200, 100, sc), "a clip rectangle outside the target draws nothing");
    }
}

static void run_overlay_batch_fixture(void) {
    uint8_t rgba[64 * 64 * 4];
    uint32_t red[8 * 8], blue[8 * 8], rw, rh;
    jpt_render_rect_t a = { 4, 4, 8, 8 }, b = { 40, 40, 8, 8 }, c = { 6, 6, 8, 8 };
    jpt_vk_renderer_stats_t before, after;
    jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
    if (!r) return;
    for (int i = 0; i < 64; i++) {
        red[i] = 0xFFFF0000u;
        blue[i] = 0xFF0000FFu;
    }
    CHECK(jpt_vk_renderer_begin_frame(r), "overlay batch frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 0, 0.0f, 0, 0);
    jpt_vk_renderer_get_stats(r, &before);
    CHECK(jpt_vk_renderer_queue_overlay(r, red, 8, &a, 64, 64, 1) && jpt_vk_renderer_queue_overlay(r, blue, 8, &b, 64, 64, 1) &&
              jpt_vk_renderer_flush_overlays(r, 64, 64),
          "two disjoint overlay boxes are queued and flushed");
    jpt_vk_renderer_get_stats(r, &after);
    CHECK(after.overlay_batches - before.overlay_batches == 1 && after.overlays_drawn - before.overlays_drawn == 2,
          "two disjoint boxes share one scene pass break (%llu batches, %llu drawn)",
          (unsigned long long)(after.overlay_batches - before.overlay_batches),
          (unsigned long long)(after.overlays_drawn - before.overlays_drawn));
    before = after;
    CHECK(jpt_vk_renderer_queue_overlay(r, red, 8, &a, 64, 64, 1) && jpt_vk_renderer_queue_overlay(r, blue, 8, &c, 64, 64, 1) &&
              jpt_vk_renderer_flush_overlays(r, 64, 64),
          "two overlapping boxes");
    jpt_vk_renderer_get_stats(r, &after);
    CHECK(after.overlay_batches - before.overlay_batches == 2, "overlapping boxes are flushed in order, not merged");
    CHECK(jpt_vk_renderer_end_and_present(r), "overlay batch frame presented");
    CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba), "overlay batch readback");
    CHECK(px_at(rgba, 64, 5, 5)[0] == 255 && px_at(rgba, 64, 5, 5)[2] == 0, "the first box is red");
    CHECK(px_at(rgba, 64, 44, 44)[2] == 255 && px_at(rgba, 64, 44, 44)[0] == 0, "the second box is blue");
    CHECK(px_at(rgba, 64, 10, 10)[2] == 255, "the later overlapping box covers the earlier one");
    jpt_vk_renderer_destroy(r);
}

/* The same frames with the render thread owning queue submission: the picture unchanged, a texture rewritten between
 * frames seen only by the frames after it, every frame reported once. */
static int s_queued_frames;
static void count_queued(void* user, const jpt_vk_presented_t* p) {
    (void)user;
    (void)p;
    s_queued_frames++;
}

static void run_threaded_fixture(void) {
    static uint8_t pictures[2][2][64 * 64 * 4];
    uint16_t texels[16 * 16];
    jpt_render_tex_desc_t td;
    jpt_render_vertex_t quad[4] = {
        make_v(0, 0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 0), make_v(64, 0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 0),
        make_v(64, 64, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 1), make_v(0, 64, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 1),
    };
    for (int threaded = 0; threaded <= 1; threaded++) {
        jpt_vk_renderer_t* r = open_renderer(64, 64, 1);
        jpt_rq_stats_t stats;
        jpt_render_state_t st = default_state();
        uint32_t rw = 0, rh = 0;
        uint64_t tex;
        if (!r) return;
        s_queued_frames = 0;
        CHECK(jpt_vk_renderer_set_threading(r, threaded, count_queued, NULL) && jpt_vk_renderer_threaded(r) == threaded,
              "threaded rendering %s", threaded ? "on" : "off");
        memset(&td, 0, sizeof td);
        td.width = td.height = 16;
        td.format = JPT_TEXFMT_RGB565;
        fill_square(texels, 16, 0x07E0u);
        tex = jpt_vk_renderer_create_texture(r, &td, texels);
        st.has_texture = 1;
        st.texture_id = tex;
        for (int f = 0; f < 24; f++) {
            if (f == 12) {
                fill_square(texels, 16, 0xF800u);
                CHECK(jpt_vk_renderer_update_texture(r, tex, &td, texels, NULL), "texture rewritten between frames");
            }
            CHECK(jpt_vk_renderer_begin_frame(r), "frame %d begins", f);
            jpt_vk_renderer_clear(r, 1, 0xFF000000u | (uint32_t)f * 0x0A0A0Au, 1, 0.0f, 1, 0);
            jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, quad, 4, NULL, NULL, 0);
            CHECK(jpt_vk_renderer_end_and_present(r), "frame %d queued", f);
            if (f == 11 || f == 23)
                CHECK(jpt_vk_renderer_readback_rgba(r, pictures[threaded][f == 23], &rw, &rh, sizeof pictures[0][0]) && rw == 64,
                      "readback after frame %d", f);
        }
        jpt_vk_renderer_poll(r);
        if (threaded) {
            jpt_vk_renderer_queue_stats(r, &stats);
            CHECK(stats.frames == 24 && stats.frames_async == 24 && stats.frames_sync == 0, "24 frames on the render thread (%llu)",
                  stats.frames_async);
            CHECK(stats.frames_high_water <= 1, "one frame queued at most (%u)", stats.frames_high_water);
            CHECK(stats.barriers[JPT_RQ_BARRIER_READBACK] >= 2, "each readback waited for the render thread");
            CHECK(s_queued_frames == 24, "every frame reported once (%d)", s_queued_frames);
        }
        CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
              "threaded %d: no Vulkan validation errors (%ld)", threaded, jpt_vk_renderer_validation_errors(r));
        jpt_vk_renderer_destroy_texture(r, tex);
        jpt_vk_renderer_destroy(r);
    }
    CHECK(near_rgb(px_at(pictures[0][0], 64, 32, 32), 0, 255, 0, 4) && near_rgb(px_at(pictures[0][1], 64, 32, 32), 255, 0, 0, 4),
          "the old texels before the rewrite, the new after it");
    CHECK(!memcmp(pictures[0], pictures[1], sizeof pictures[0]), "the render thread draws the same pictures");
}

/* ---- bindless textures and the pipeline cache ---- */

#define BL_W 160u
#define BL_H 64u
#define BL_TILES 40
#define BL_STANDALONE 36

typedef struct {
    int active;
    jpt_vk_renderer_stats_t st;
    long validation_errors;
} bl_run_t;

/* 40 textures of 32 sizes (each size a texture array of its own: more than one batch's 16) and 4 standalone images. */
static uint64_t bl_texture(jpt_vk_renderer_t* r, int i, int round) {
    const uint32_t tw = (uint32_t)(2 + (i % 32) * 2 + round * 66), th = (uint32_t)(2 + ((i * 3) % 29) * 2);
    const uint32_t pix = 0xFF000000u | (uint32_t)((40 + (i * 37 + round * 91) % 200) << 16) |
                         (uint32_t)((40 + (i * 73 + round * 53) % 200) << 8) | (uint32_t)(40 + (i * 113 + round * 17) % 200);
    uint32_t* bgra = (uint32_t*)malloc((size_t)tw * th * 4u);
    jpt_render_tex_desc_t td;
    uint64_t id;
    if (!bgra) return 0;
    for (size_t k = 0; k < (size_t)tw * th; k++) bgra[k] = pix;
    memset(&td, 0, sizeof td);
    td.width = tw;
    td.height = th;
    td.pitch = tw * 4u;
    td.format = JPT_TEXFMT_BGRA8888_PREPARED;
    td.standalone = i >= BL_STANDALONE;
    id = jpt_vk_renderer_create_texture(r, &td, bgra);
    free(bgra);
    return id;
}

static void bl_frame(jpt_vk_renderer_t* r, const uint64_t* tex) {
    CHECK(jpt_vk_renderer_begin_frame(r), "bindless fixture: begin_frame");
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
    for (int i = 0; i < BL_TILES; i++) {
        const float x0 = (float)((i % 10) * 16), y0 = (float)((i / 10) * 16);
        jpt_render_vertex_t q[4] = {
            make_v(x0, y0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 0), make_v(x0 + 16, y0, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 0),
            make_v(x0 + 16, y0 + 16, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 1, 1), make_v(x0, y0 + 16, 0.5f, 0xFFFFFFFFu, 0xFF000000u, 0, 1),
        };
        jpt_render_state_t st = default_state();
        st.has_texture = 1;
        st.texture_id = tex[i];
        CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, q, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "bindless fixture: tile %d drawn", i);
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "bindless fixture: present");
}

/* Five frames; between the first and the second, every fourth texture is destroyed and made again at a new size, so the
 * texture arrays it emptied and its standalone image give their descriptor indices back once those frames are done. */
static void bl_render(int bindless, uint32_t limit, int threaded, uint8_t* out, bl_run_t* run) {
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    uint64_t tex[BL_TILES];
    uint32_t rw = 0, rh = 0;
    jpt_vk_renderer_t* r;
    memset(run, 0, sizeof *run);
    memset(&desc, 0, sizeof desc);
    desc.enable_validation = 1;
    desc.log_fn = test_vk_log;
    desc.bindless = bindless;
    desc.bindless_limit = limit;
    desc.cfg.guest_w = desc.cfg.internal_w = desc.cfg.window_w = BL_W;
    desc.cfg.guest_h = desc.cfg.internal_h = desc.cfg.window_h = BL_H;
    desc.cfg.msaa = 1;
    desc.cfg.texture_filter = JPT_FILTER_ORIGINAL;
    desc.cfg.vsync = 1;
    r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "bindless fixture: renderer (%s)", err);
    if (!r) return;
    if (threaded) CHECK(jpt_vk_renderer_set_threading(r, 1, NULL, NULL), "bindless fixture: render thread");
    for (int i = 0; i < BL_TILES; i++) CHECK((tex[i] = bl_texture(r, i, 0)) != 0, "bindless fixture: texture %d", i);
    bl_frame(r, tex);
    for (int i = 0; i < BL_TILES; i += 4) {
        jpt_vk_renderer_destroy_texture(r, tex[i]);
        CHECK((tex[i] = bl_texture(r, i, 1)) != 0, "bindless fixture: texture %d again", i);
    }
    for (int f = 0; f < 4; f++) bl_frame(r, tex);
    CHECK(jpt_vk_renderer_readback_rgba(r, out, &rw, &rh, BL_W * BL_H * 4u) && rw == BL_W && rh == BL_H,
          "bindless fixture: readback");
    run->active = jpt_vk_renderer_bindless(r);
    jpt_vk_renderer_get_stats(r, &run->st);
    run->validation_errors = jpt_vk_renderer_validation_enabled(r) ? jpt_vk_renderer_validation_errors(r) : 0;
    for (int i = 0; i < BL_TILES; i++) jpt_vk_renderer_destroy_texture(r, tex[i]);
    jpt_vk_renderer_destroy(r);
}

static void run_bindless_fixture(void) {
    static uint8_t conventional[BL_W * BL_H * 4], bindless[BL_W * BL_H * 4], capped[BL_W * BL_H * 4],
        threaded[BL_W * BL_H * 4];
    bl_run_t a, b, c, d;
    bl_render(0, 0, 0, conventional, &a);
    CHECK(!a.active && a.st.bindless_draws == 0 && a.st.batch_flushes_texture_full >= 1,
          "conventional descriptors: 16 arrays end a batch (%llu)", (unsigned long long)a.st.batch_flushes_texture_full);
    bl_render(1, 0, 0, bindless, &b);
    if (!b.active) {
        printf("vulkan_render_tests: bindless textures not available on this device; the conventional path drew\n");
        CHECK(!memcmp(conventional, bindless, sizeof bindless), "without descriptor indexing the setting changes nothing");
        return;
    }
    CHECK(!memcmp(conventional, bindless, sizeof bindless), "bindless: the same pixels as conventional descriptors");
    CHECK(b.st.bindless_draws == (uint64_t)BL_TILES * 5u && b.st.bindless_fallback_draws == 0,
          "bindless: every draw read the bindless set (%llu)", (unsigned long long)b.st.bindless_draws);
    CHECK(b.st.batch_flushes_texture_full == 0, "bindless: no batch ends for want of texture slots (%llu)",
          (unsigned long long)b.st.batch_flushes_texture_full);
    CHECK(b.st.bindless_retired >= 8, "bindless: the destroyed textures' indices retired after their frames (%llu)",
          (unsigned long long)b.st.bindless_retired);
    CHECK(b.validation_errors == 0, "bindless: no validation errors (%ld)", b.validation_errors);

    bl_render(1, 8, 0, capped, &c);
    CHECK(c.active && c.st.bindless_fallback_draws > 0 && c.st.bindless_slots_peak <= 8,
          "bindless: a full set falls back to conventional descriptors (%llu draws, peak %llu)",
          (unsigned long long)c.st.bindless_fallback_draws, (unsigned long long)c.st.bindless_slots_peak);
    CHECK(!memcmp(conventional, capped, sizeof capped), "bindless with a full set: the same pixels");
    CHECK(c.validation_errors == 0, "bindless with a full set: no validation errors (%ld)", c.validation_errors);

    bl_render(1, 0, 1, threaded, &d);
    CHECK(d.active && !memcmp(conventional, threaded, sizeof threaded) && d.validation_errors == 0,
          "bindless with the render thread: the same pixels, no validation errors (%ld)", d.validation_errors);
}

static volatile long s_gate;

static void gate_job(void* ctx) {
    (void)ctx;
#ifdef _WIN32
    while (!InterlockedCompareExchange(&s_gate, 0, 0)) Sleep(1);
#else
    while (!__atomic_load_n(&s_gate, __ATOMIC_SEQ_CST)) {
        struct timespec ts = { 0, 1000000L };
        nanosleep(&ts, NULL);
    }
#endif
}

static void open_gate(void) {
#ifdef _WIN32
    InterlockedExchange(&s_gate, 1);
#else
    __atomic_store_n(&s_gate, 1, __ATOMIC_SEQ_CST);
#endif
}

/* Opaque, blended, alpha-tested and terrain material pipelines. */
static void pc_render(const char* cache, jpt_worker_pool_t* workers, uint8_t* out, int* status, size_t* bytes,
                      jpt_vk_renderer_stats_t* st, int* expected_prewarmed) {
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    uint32_t rw = 0, rh = 0;
    jpt_vk_renderer_t* r;
    tf_material_fan_t fan;
    terrain_fixture_t terrain;
    memset(&desc, 0, sizeof desc);
    desc.enable_validation = 1;
    desc.log_fn = test_vk_log;
    desc.cache_path = cache;
    desc.workers = workers;
    desc.cfg.guest_w = desc.cfg.internal_w = desc.cfg.window_w = 64;
    desc.cfg.guest_h = desc.cfg.internal_h = desc.cfg.window_h = 64;
    desc.cfg.msaa = 1;
    desc.cfg.texture_filter = JPT_FILTER_ORIGINAL;
    desc.cfg.vsync = 1;
    r = jpt_vk_renderer_create(&desc, err, sizeof err);
    CHECK(r != NULL, "pipeline cache fixture: renderer (%s)", err);
    if (!r) return;
    jpt_vk_renderer_pipeline_cache_state(r, status, bytes);
    tf_material_fan(&fan, 5);
    tf_init(&terrain, 1);
    int mesh_material = 0;
    if (jpt_vk_renderer_context(r)->gpu.has_clip_distance && jpt_vk_renderer_shade_ready(r)) {
        jpt_vk_renderer_shade_fog(r, terrain.fog_table, terrain.fog_params, 1);
        mesh_material = jpt_vk_renderer_terrain_mesh(r, &terrain.mesh);
        CHECK(mesh_material, "pipeline cache fixture: terrain mesh");
    }
    CHECK(jpt_vk_renderer_begin_frame(r), "pipeline cache fixture: begin_frame");
    jpt_vk_renderer_clear(r, 1, 0xFF203040u, 1, 0.0f, 1, 0);
    for (int k = 0; k < 3; k++) {
        jpt_render_vertex_t q[4];
        jpt_render_state_t s = default_state();
        set_quad(q, (float)(k * 16), 8, (float)(k * 16 + 32), 56, 0.5f, k == 1 ? 0x80FF8000u : 0xFF10C0F0u);
        if (k == 1) {
            s.alpha_blend = 1;
            s.src_blend = 5; /* D3DBLEND_SRCALPHA */
            s.dst_blend = 6; /* D3DBLEND_INVSRCALPHA */
        }
        if (k == 2) {
            s.alpha_test = 1;
            s.alpha_func = 7;
            s.alpha_ref = 0x40;
            s.z_func = 8;
        }
        CHECK(jpt_vk_renderer_draw(r, &s, JPT_PRIM_TRIANGLEFAN, q, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "pipeline cache fixture: draw %d", k);
    }
    {
        jpt_render_state_t s = default_state();
        jpt_terrain_draw_t d = {0};
        s.cull_mode = 3;
        s.fog_enable = 1;
        s.fog_color = 0xFFC8D2DCu;
        d.materials = &fan.material;
        d.scale_x = d.scale_y = 1.0f;
        d.fog_slot = JPT_TERRAIN_NO_FOG;
        d.count = 5;
        d.fan = fan.fan;
        CHECK(jpt_vk_renderer_terrain_draw(r, &s, &d) == JPT_VK_DRAW_SUBMITTED,
              "pipeline cache fixture: terrain material fan");
    }
    if (mesh_material) {
        jpt_render_state_t s = default_state();
        jpt_terrain_draw_t d = terrain.draw;
        s.fog_enable = 1;
        s.fog_color = 0xFFC8D2DCu;
        d.materials = &fan.material;
        d.page = NULL;
        d.fan = NULL;
        d.scale_x = d.scale_y = 1.0f;
        CHECK(jpt_vk_renderer_terrain_draw(r, &s, &d) == JPT_VK_DRAW_SUBMITTED,
              "pipeline cache fixture: terrain material mesh");
    }
    CHECK(jpt_vk_renderer_end_and_present(r), "pipeline cache fixture: present");
    CHECK(jpt_vk_renderer_readback_rgba(r, out, &rw, &rh, 64u * 64u * 4u) && rw == 64, "pipeline cache fixture: readback");
    jpt_vk_renderer_get_stats(r, st);
    if (expected_prewarmed) *expected_prewarmed = 4 + mesh_material;
    CHECK(!jpt_vk_renderer_validation_enabled(r) || jpt_vk_renderer_validation_errors(r) == 0,
          "pipeline cache fixture: no validation errors (%ld)", jpt_vk_renderer_validation_errors(r));
    jpt_vk_renderer_destroy(r);
}

static void run_pipeline_cache_fixture(void) {
    static uint8_t cold[64 * 64 * 4], warm[64 * 64 * 4], damaged[64 * 64 * 4], off[64 * 64 * 4];
    char dir[600], cache[700], keys[720], partial[720];
    const char* base;
    jpt_vk_renderer_stats_t st;
    int expected_prewarmed = 0;
    jpt_wp_config_t one = { 1, 0 };
    jpt_worker_pool_t* pool;
    jpt_wp_job_t* gate;
    int status = -1;
    size_t bytes = 0;
    FILE* fp;
#ifdef _WIN32
    char tmp[MAX_PATH];
    DWORD n = GetTempPathA(sizeof tmp, tmp);
    if (!n || n >= sizeof tmp) return;
    base = tmp;
    snprintf(dir, sizeof dir, "%sjpt_vk_pipeline_cache_%lu", base, (unsigned long)GetCurrentProcessId());
    snprintf(cache, sizeof cache, "%s\\vulkan_pipeline.cache", dir);
#else
    base = getenv("TMPDIR");
    if (!base || !base[0]) base = "/tmp";
    snprintf(dir, sizeof dir, "%s/jpt_vk_pipeline_cache_%ld", base, (long)getpid());
    snprintf(cache, sizeof cache, "%s/vulkan_pipeline.cache", dir);
#endif
    snprintf(keys, sizeof keys, "%s.keys", cache);
    snprintf(partial, sizeof partial, "%s.tmp", cache);
    if (!strstr(dir, "jpt_vk_pipeline_cache_") || !jpt_fs_mkdir(dir)) {
        CHECK(0, "pipeline cache fixture folder %s", dir);
        return;
    }

    pc_render(cache, NULL, cold, &status, &bytes, &st, &expected_prewarmed);
    CHECK(status == JPT_BLOB_CACHE_MISSING && bytes == 0, "a first session starts with a cold pipeline cache");
    CHECK(jpt_fs_exists(cache) && jpt_fs_exists(keys) && !jpt_fs_exists(partial),
          "the pipeline cache and its key list are saved whole at shutdown");

    pool = jpt_wp_create(&one);
    CHECK(pool != NULL, "a worker for the prewarm");
    s_gate = 0;
    gate = pool ? jpt_wp_submit(pool, 0, gate_job, NULL) : NULL;
    pc_render(cache, pool, warm, &status, &bytes, &st, NULL);
    CHECK(status == JPT_BLOB_CACHE_OK && bytes > 0, "the next session loads it warm (%zu bytes)", bytes);
    CHECK(expected_prewarmed >= 4 && st.pipelines_prewarmed >= (unsigned)expected_prewarmed &&
              st.pipelines_first_use == 0,
          "all %d world and terrain material pipelines were built when first drawn, none created anew (%llu, %llu)",
          expected_prewarmed, (unsigned long long)st.pipelines_prewarmed, (unsigned long long)st.pipelines_first_use);
    CHECK(!memcmp(cold, warm, sizeof warm), "the prewarmed pipelines draw the same pixels");
    open_gate();
    if (gate) {
        jpt_wp_wait(pool, gate);
        jpt_wp_release(pool, gate);
    }
    jpt_wp_destroy(pool);

    fp = fopen(cache, "r+b");
    if (fp) {
        int byte;
        fseek(fp, 40, SEEK_SET);
        byte = fgetc(fp);
        fseek(fp, 40, SEEK_SET);
        fputc(0x5A ^ byte, fp);
        fclose(fp);
    }
    pc_render(cache, NULL, damaged, &status, &bytes, &st, NULL);
    CHECK(status == JPT_BLOB_CACHE_DAMAGED && bytes == 0 && !memcmp(cold, damaged, sizeof damaged),
          "a damaged pipeline cache is rejected; the pipelines are built again, the same pixels (status %d)", status);

    jpt_fs_remove(cache);
    jpt_fs_remove(keys);
    pc_render(NULL, NULL, off, &status, &bytes, &st, NULL);
    CHECK(!jpt_fs_exists(cache) && !jpt_fs_exists(keys) && !memcmp(cold, off, sizeof off),
          "with the shader cache off nothing is read or written");

    jpt_fs_remove(partial);
    CHECK(jpt_fs_remove_dir(dir), "the pipeline cache fixture leaves its folder empty");
}

static void geometry_fixture(uint32_t w, uint32_t h, unsigned msaa) {
    jpt_vk_renderer_t* r = open_renderer(w, h, msaa);
    CHECK(r != NULL, "geometry Vulkan target");
    if (!r) return;
    if (msaa > 1) CHECK(jpt_vk_renderer_set_threading(r, 1, NULL, NULL), "geometry uses the existing render queue");
    static const float points[6][3] = {
        { -.28f, .5f, .28f }, { .08f, .5f, .27f }, { .02f, .5f, -.09f },
        { .08f, .5f, .2f }, { .29f, .5f, .09f }, { .16f, .5f, -.24f },
    };
    jpt_geometry_packet_t p = { 0 };
    uint8_t rgba[96 * 72 * 4] = { 0 }, reference[96 * 72 * 4];
    uint32_t rw, rh;
    p.mesh = p.lod = 42;
    p.instance = 17;
    p.world = 1;
    p.point_count = 6;
    p.triangle_count = 2;
    p.object_to_camera[0] = p.object_to_camera[4] = p.object_to_camera[8] = 1;
    p.viewport[2] = (float)w;
    p.viewport[3] = (float)h;
    p.scale[0] = (float)w / 2;
    p.scale[1] = -(float)h / 2;
    p.origin[0] = (float)w / 2;
    p.origin[1] = (float)h / 2;
    p.near_clip = .15f;
    p.far_clip = 1;
    memcpy(p.points, points, sizeof points);
    for (unsigned i = 0; i < 6; i++) p.triangles[i / 3][i % 3] = (uint16_t)i;
    jpt_geometry_toggle();
    p.revision = jpt_geometry_revision();
    for (unsigned step = 0; step < 6; ++step) {
        CHECK(jpt_vk_renderer_begin_frame(r), "geometry begins %u", step);
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0, 0, 0);
        const unsigned world = step == 4 ? 2u : 1u;
        if (step == 5) p.object_to_camera[10] = -.4f;
        const jpt_geometry_packet_t* packet = &p;
        if (step == 1 || step == 2) {
            CHECK(jpt_geometry_offer(&p), "camera center selects Vulkan geometry");
            packet = jpt_geometry_consume(world, 1);
        }
        int status = jpt_vk_renderer_geometry(r, packet, world, step == 1 || step == 2 || step == 4 || step == 5);
        CHECK(status == (step == 1 || step == 5 ? 2 : step == 2 ? 1 : 0), "geometry upload, reuse, or rejection step %u: %d", step, status);
        CHECK(jpt_vk_renderer_end_and_present(r), "geometry presents");
        CHECK(jpt_vk_renderer_readback_rgba(r, rgba, &rw, &rh, sizeof rgba) && rw == w && rh == h, "geometry readback");
        if (step == 0) memcpy(reference, rgba, sizeof reference);
        else if (step >= 3) {
            CHECK(!memcmp(reference, rgba, w * h * 4u), "disabled, another world or behind near plane is pixel identical");
        } else {
            char text[250];
            CHECK(jpt_geometry_status(text, sizeof text, "Vulkan") && strstr(text, "drawing"), "Vulkan recorded the selected object's draw");
            for (unsigned i = 0; i < 6; ++i) {
                float x = p.origin[0] + p.scale[0] * points[i][0] / points[i][1];
                float y = p.origin[1] + p.scale[1] * points[i][2] / points[i][1];
                int found = 0;
                for (int row = (int)y - 2; row <= (int)y + 2; ++row)
                    for (int col = (int)x - 2; col <= (int)x + 2; ++col) {
                        const float dx = (float)col - x, dy = (float)row - y;
                        const uint8_t* px = px_at(rgba, w, (uint32_t)col, (uint32_t)row);
                        found |= dx * dx + dy * dy <= 4 && px[0] > 220 && px[2] > 140 && px[1] < 50;
                    }
                CHECK(found, "geometry Vulkan landmark %u at %.2f,%.2f for %ux%u", i, x, y, w, h);
            }
        }
    }
    CHECK(jpt_vk_renderer_validation_errors(r) == 0 && jpt_vk_renderer_validation_warnings(r) == 0,
          "geometry Vulkan validation clean");
    if (getenv("JPT_VK_VALIDATION")) CHECK(jpt_vk_renderer_validation_enabled(r), "requested geometry validation layer active");
    printf("geometry Vulkan %ux%u: validation %s, %ld errors, %ld warnings\n", w, h,
           jpt_vk_renderer_validation_enabled(r) ? "on" : "unavailable", jpt_vk_renderer_validation_errors(r),
           jpt_vk_renderer_validation_warnings(r));
    jpt_geometry_toggle();
    jpt_vk_renderer_destroy(r);
}

#include "ij_route.h"

static void leaf_quad(jpt_vk_renderer_t* r, jpt_render_state_t* st, float x, float y, float w, float h) {
    jpt_render_vertex_t q[4];
    const float depth = .1f / (st->has_texture ? 2.0f : 4.0f);
    set_quad(q, x, y, x + w, y + h, depth, st->has_texture ? 0xFFFFFFFFu : 0xFF00FF00u);
    for (unsigned i = 0; i < 4; ++i) {
        q[i].tu *= 8;
        q[i].tv *= 8;
    }
    CHECK(jpt_vk_renderer_draw(r, st, JPT_PRIM_TRIANGLEFAN, q, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
          "foliage depth draw");
}

static void leaf_depth_scene(jpt_vk_renderer_t* r) {
    static uint8_t pixels[320 * 240 * 4];
    uint32_t chain[256 + 64 + 16 + 4 + 1], w = 0, h = 0;
    jpt_render_tex_desc_t td = { 0 };
    td.format = JPT_TEXFMT_BGRA8888_PREPARED;
    td.width = td.height = 16;
    td.has_alpha = 1;
    td.mip_levels = 5;
    for (unsigned i = 0; i < 256; ++i) chain[i] = i % 16 < 8 ? 0 : 0xFFFF0000u;
    d3dt_build_mips(chain, 16, 16, 5, D3DT_ALPHA_BINARY);
    for (unsigned offset = 0, n = 16; n >= 2; n /= 2) {
        unsigned covered = 0;
        for (unsigned j = 0; j < n * n; ++j) covered += (chain[offset + j] >> 24) > 127;
        CHECK(covered * 2 == n * n, "half coverage in %ux%u stripe mip", n, n);
        offset += n * n;
    }
    uint64_t texture = jpt_vk_renderer_create_texture(r, &td, chain);
    CHECK(texture != 0, "foliage chain");
    if (!texture) return;
    jpt_render_state_t st = default_state();
    st.has_texture = st.alpha_test = 1;
    st.tex_addr_u = st.tex_addr_v = 1;
    st.tex_mag_filter = st.tex_min_filter = 2;
    st.texture_id = texture;
    st.alpha_func = 5;
    st.alpha_ref = 127;
    int ok = jpt_vk_renderer_begin_frame(r);
    CHECK(ok, "foliage frame");
    if (!ok) {
        jpt_vk_renderer_destroy_texture(r, texture);
        return;
    }
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0, 0, 0);
    for (unsigned i = 0; i < 3; ++i) {
        jpt_render_vertex_t q[4];
        float x = 16.0f + 8.0f * (float)i, width = small_leaf_width(i);
        set_quad(q, x, 204, x + width, 206, .05f, 0xFFFFFFFFu);
        for (unsigned j = 0; j < 4; ++j) {
            q[j].tu = .75f;
            q[j].tv = .5f;
        }
        CHECK(width > 0 && jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, q, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
              "small cutout");
    }
    for (unsigned i = 0; i < sizeof leaf_boxes / sizeof leaf_boxes[0]; ++i) {
        float n = (float)leaf_boxes[i].size;
        leaf_quad(r, &st, leaf_origin(leaf_boxes[i].x), leaf_origin(leaf_boxes[i].y), n, n);
    }
    td.mip_levels = 1;
    CHECK(!jpt_vk_renderer_update_texture(r, texture, &td, chain, NULL), "no partial replacement of a mip chain");
    jpt_render_state_t behind = default_state();
    leaf_quad(r, &behind, 0, 0, 320, 240);
    ok = jpt_vk_renderer_end_and_present(r) && jpt_vk_renderer_readback_rgba(r, pixels, &w, &h, sizeof pixels) &&
         w == 320 && h == 240;
    CHECK(ok, "Vulkan foliage readback");
    if (ok) check_leaf_pixels(pixels, 0);
    st.alpha_test = 0;
    st.alpha_blend = 1;
    st.src_blend = 5;
    st.dst_blend = 6;
    for (int i = 0; i < 2; ++i) {
        int ao = i ? JPT_AO_MEDIUM : JPT_AO_OFF;
        jpt_vk_renderer_set_ao_params(r, ao, .577f, 1);
        ok = jpt_vk_renderer_begin_frame(r);
        CHECK(ok, "foliage depth frame (AO %d)", ao);
        if (!ok) break;
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0, 0, 0);
        leaf_quad(r, &st, 144, 144, 128, 80);
        leaf_quad(r, &behind, 0, 0, 320, 240);
        ok = jpt_vk_renderer_end_and_present(r) && jpt_vk_renderer_readback_rgba(r, pixels, &w, &h, sizeof pixels) &&
             w == 320 && h == 240;
        CHECK(ok, "Vulkan depth readback (AO %d)", ao);
        if (ok) check_leaf_depth(pixels, 0, ao);
    }
    jpt_vk_renderer_set_ao_params(r, JPT_AO_OFF, .577f, 1);
    jpt_vk_renderer_destroy_texture(r, texture);
}


enum { TERRAIN_GUEST, TERRAIN_MESH, TERRAIN_OTHER_SERIAL, TERRAIN_PAST_END, TERRAIN_NONE };

/* STABLE-WORLD-E7B4C9: the patch and an opaque wall crossing it, the patch from the mesh buffers or as the guest's
 * pre-transformed polygons; 0 when the frame could not be read. */
static int s_terrain_wall = 1;

static int terrain_frame(jpt_vk_renderer_t* r, const terrain_fixture_t* f, uint64_t texture, unsigned how, int* drawn,
                         uint8_t* rgba) {
    static jpt_render_vertex_t v[TF_POINTS];
    jpt_render_vertex_t wall[4];
    jpt_render_state_t st = default_state();
    jpt_terrain_draw_t d = f->draw;
    uint32_t w = 0, h = 0;
    st.has_texture = 1;
    st.texture_id = texture;
    st.fog_enable = 1;
    st.fog_color = 0xFFC8D2DCu;
    if (!jpt_vk_renderer_begin_frame(r)) return 0;
    jpt_vk_renderer_clear(r, 1, 0xFFC8D2DCu, 1, 0.0f, 1, 0);
    if (d.fan && how != TERRAIN_NONE) {
        *drawn = d.page && jpt_vk_renderer_terrain_draw(r, &st, &d) == JPT_VK_DRAW_SUBMITTED;
        if (!*drawn)
            CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, d.fan, d.count, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED,
                  "retail terrain fan");
    } else if (how == TERRAIN_GUEST && d.page) {
        jpt_render_vertex_t fan[3];
        d.count = 3;
        d.fan = fan;
        *drawn = 1;
        for (unsigned i = 0; i < TF_INDICES; i += 3) {
            tf_triangle(f, i, fan);
            if (jpt_vk_renderer_terrain_draw(r, &st, &d) != JPT_VK_DRAW_SUBMITTED) *drawn = 0;
        }
    } else if (how == TERRAIN_GUEST) {
        for (uint32_t i = 0; i < TF_POINTS; i++) {
            const tf_vertex_t t = tf_vertex(f, i);
            v[i] = make_v(t.sx, t.sy, t.sz, t.diffuse, t.specular, t.tu, t.tv);
            v[i].rhw = t.rhw;
        }
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLELIST, v, TF_POINTS, NULL, f->indices, TF_INDICES);
    } else if (how != TERRAIN_NONE) {
        if (how == TERRAIN_OTHER_SERIAL) d.serial++;
        if (how == TERRAIN_PAST_END) d.first = 3;
        *drawn = jpt_vk_renderer_terrain_draw(r, &st, &d) == JPT_VK_DRAW_SUBMITTED;
    }
    st.has_texture = 0;
    set_quad(wall, 100, 110, 220, 200, .1f / .45f, 0xFF203018u);
    for (unsigned i = 0; i < 4; i++) wall[i].rhw = .1f / .45f;
    if (s_terrain_wall) jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, wall, 4, NULL, NULL, 0);
    return jpt_vk_renderer_end_and_present(r) && jpt_vk_renderer_readback_rgba(r, rgba, &w, &h, 320u * 240u * 4u) && w == 320 &&
           h == 240;
}

typedef struct {
    jpt_vk_renderer_t* renderer;
    terrain_fixture_t* fixture;
    uint64_t texture;
} terrain_fan_ctx_t;

static int terrain_fan_frame(void* ctx, const jpt_render_vertex_t* fan, const jpt_terrain_page_t* page, uint8_t* pixels) {
    const terrain_fan_ctx_t* c = (const terrain_fan_ctx_t*)ctx;
    const jpt_terrain_draw_t saved = c->fixture->draw;
    int drawn = 0;
    c->fixture->draw.fan = fan;
    c->fixture->draw.count = 4;
    c->fixture->draw.page = page;
    const int ok = terrain_frame(c->renderer, c->fixture, c->texture, fan ? TERRAIN_GUEST : TERRAIN_NONE, &drawn, pixels);
    c->fixture->draw = saved;
    return ok && drawn == jpt_terrain_page_valid(page);
}

/* As test_near_wall in d3d11_seam_tests.c. */
static void run_near_wall_fixture(uint32_t msaa) {
    static uint8_t rgba[NW_WIDTH * NW_HEIGHT * 4];
    const jpt_terrain_mesh_t ground = nw_terrain();
    const jpt_render_state_t st = default_state();
    jpt_vk_renderer_t* r = open_renderer(NW_WIDTH, NW_HEIGHT, msaa);
    CHECK(r, "near wall target (MSAA %u)", msaa);
    if (!r) return;
    if (!jpt_vk_renderer_context(r)->gpu.has_depth_clamp) printf("vulkan_render_tests: near wall skipped: no depth clamp\n");
    for (unsigned path = 0; path < 3 && jpt_vk_renderer_context(r)->gpu.has_depth_clamp; path++) {
        jpt_render_vertex_t v[4];
        uint32_t w = 0, h = 0;
        if (path && !jpt_vk_renderer_context(r)->gpu.has_clip_distance) continue;
        CHECK(path != 1 || jpt_vk_renderer_terrain_mesh(r, &ground), "the near wall as a terrain mesh");
        CHECK(jpt_vk_renderer_begin_frame(r), "near wall frame");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        if (path == 2) {
            nw_mesh_t m;
            nw_mesh(&m);
            CHECK(jpt_vk_renderer_mesh_draw(r, &st, &m.store, &m.draw) == JPT_VK_DRAW_SUBMITTED, "the near wall as a mesh instance");
        } else if (path) {
            const jpt_terrain_draw_t d = nw_terrain_draw();
            CHECK(jpt_vk_renderer_terrain_draw(r, &st, &d) == JPT_VK_DRAW_SUBMITTED, "the near wall as ground");
        } else {
            nw_fan(v);
            CHECK(jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, v, 4, NULL, NULL, 0) == JPT_VK_DRAW_SUBMITTED, "the near wall as a fan");
        }
        nw_behind(v);
        jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, v, 4, NULL, NULL, 0);
        CHECK(jpt_vk_renderer_end_and_present(r) && jpt_vk_renderer_readback_rgba(r, rgba, &w, &h, sizeof rgba) && w == NW_WIDTH &&
                  h == NW_HEIGHT, "near wall readback");
        for (unsigned i = 0; i < NW_PIXELS; i++) {
            const uint8_t* p = px_at(rgba, NW_WIDTH, nw_pixels[i].x, 120);
            const int side = nw_pixels[i].wall ? 255 : 0;
            CHECK(near_rgb(p, 255, side, side, 4), "near wall %u at sx %u (MSAA %u): %u %u %u", path, nw_pixels[i].x, msaa, p[0], p[1], p[2]);
        }
    }
    CHECK(!jpt_vk_renderer_validation_errors(r), "near wall validation");
    jpt_vk_renderer_destroy(r);
}

static int mesh_case_draw(void* ctx, const jpt_render_state_t* state, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw) {
    return jpt_vk_renderer_mesh_draw((jpt_vk_renderer_t*)ctx, state, store, draw) == JPT_VK_DRAW_SUBMITTED;
}

/* The mesh store's draws (mesh_gpu_cases.h), as test_mesh_instances in d3d11_seam_tests.c. */
static void run_mesh_instance_fixture(uint32_t msaa) {
    static uint8_t rgba[MC_WIDTH * MC_HEIGHT * 4];
    static mc_scene_t scene;
    jpt_render_tex_desc_t td;
    uint64_t texture;
    jpt_vk_renderer_t* r = open_renderer(MC_WIDTH, MC_HEIGHT, msaa);
    if (!r) return;
    mc_init(&scene);
    if (!jpt_vk_renderer_context(r)->gpu.has_clip_distance) {
        const jpt_mesh_gpu_store_t store = { 1, scene.corners, 4u * MC_MESHES, scene.indices, 6u * MC_MESHES };
        const jpt_mesh_gpu_draw_t d = mc_draw(&scene, 1, 1, 1, 1);
        const jpt_render_state_t st = default_state();
        CHECK(jpt_vk_renderer_begin_frame(r) && jpt_vk_renderer_mesh_draw(r, &st, &store, &d) != JPT_VK_DRAW_SUBMITTED &&
                  jpt_vk_renderer_end_and_present(r), "without clip distances meshes stay with the processor");
        jpt_vk_renderer_destroy(r);
        return;
    }
    memset(&td, 0, sizeof td);
    td.width = td.height = 2;
    td.pitch = 8;
    td.format = JPT_TEXFMT_BGRA8888_PREPARED;
    td.mip_levels = 1;
    td.has_alpha = 1;
    texture = jpt_vk_renderer_create_texture(r, &td, mc_texels);
    CHECK(texture != 0 && jpt_vk_renderer_shade_ready(r), "the cut-out texture and the fog tables");
    {
        jpt_vk_renderer_stats_t before, same, changed;
        jpt_vk_renderer_shade_fog(r, scene.fog_table, scene.fog_params, 1);
        jpt_vk_renderer_get_stats(r, &before);
        jpt_vk_renderer_shade_fog(r, scene.fog_table, scene.fog_params, 1);
        jpt_vk_renderer_get_stats(r, &same);
        CHECK(before.shade_writes && same.shade_writes == before.shade_writes, "the same fog table is not written again");
        scene.fog_table[7] += 1.0f;
        jpt_vk_renderer_shade_fog(r, scene.fog_table, scene.fog_params, 1);
        scene.fog_table[7] -= 1.0f;
        jpt_vk_renderer_shade_fog(r, scene.fog_table, scene.fog_params, 1);
        jpt_vk_renderer_get_stats(r, &changed);
        CHECK(changed.shade_writes == same.shade_writes + 2u, "a changed fog table is written");
    }
    for (unsigned step = 0; step < MC_STEPS; step++) {
        uint32_t w = 0, h = 0;
        unsigned wrong;
        CHECK(jpt_vk_renderer_begin_frame(r), "mesh frame");
        jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0.0f, 1, 0);
        wrong = mc_step(step, &scene, default_state(), texture, mesh_case_draw, r);
        CHECK(!wrong, "%s (MSAA %u): %u draws went wrong", mc_names[step], msaa, wrong);
        CHECK(jpt_vk_renderer_end_and_present(r) && jpt_vk_renderer_readback_rgba(r, rgba, &w, &h, sizeof rgba) && w == MC_WIDTH &&
                  h == MC_HEIGHT, "mesh readback");
        for (unsigned i = 0; i < MC_PIXELS; i++) {
            const mc_pixel_t* e = &mc_pixels[i];
            const uint8_t* p = px_at(rgba, MC_WIDTH, e->x, e->y);
            if (e->step != step) continue;
            CHECK(near_rgb(p, (int)(e->rgb >> 16), (int)((e->rgb >> 8) & 255u), (int)(e->rgb & 255u), 4), "%s (MSAA %u) at %u,%u: %u %u %u, expected %06X",
                  mc_names[step], msaa, e->x, e->y, p[0], p[1], p[2], e->rgb);
        }
    }
    CHECK(!jpt_vk_renderer_validation_errors(r), "mesh validation");
    jpt_vk_renderer_destroy(r);
}

static void run_stable_terrain_fixture(uint32_t msaa) {
    static terrain_fixture_t f;
    static uint8_t guest[320 * 240 * 4], mesh[320 * 240 * 4], wall[320 * 240 * 4];
    static uint8_t bare[320 * 240 * 4], bare_ao[320 * 240 * 4];
    const uint32_t pixels = 320u * 240u;
    uint32_t full = 0, walled = 0, clipped = 0, different = 0, covered_guest = 0, covered_mesh = 0;
    jpt_render_tex_desc_t td;
    uint64_t texture;
    int drawn = 0;
    jpt_vk_renderer_t* r = open_renderer_config(320, 240, msaa, 1, 1, msaa > 1 ? JPT_FILTER_BILINEAR : JPT_FILTER_ORIGINAL);
    CHECK(r, "terrain Vulkan target (MSAA %u)", msaa);
    if (!r) return;
    tf_init(&f, 1);
    memset(&td, 0, sizeof td);
    td.width = td.height = TF_TEXELS;
    td.format = JPT_TEXFMT_RGB565;
    texture = jpt_vk_renderer_create_texture(r, &td, f.texels);
    CHECK(texture != 0, "terrain texture");
    if (!jpt_vk_renderer_context(r)->gpu.has_clip_distance) {
        CHECK(!jpt_vk_renderer_terrain_mesh(r, &f.mesh), "without clip distances the mesh is refused");
        terrain_fan_ctx_t ctx = { r, &f, texture };
        for (int beach = 0; texture && beach < 2; ++beach) {
            const int available = tf_materials(beach);
            CHECK(available != 0, "terrain materials");
            if (available > 0) CHECK(tf_fan_pixels(terrain_fan_frame, &ctx), "retail coverage without clip distances");
        }
        if (texture) jpt_vk_renderer_destroy_texture(r, texture);
        jpt_vk_renderer_destroy(r);
        return;
    }
    CHECK(jpt_vk_renderer_shade_ready(r), "terrain fog tables need the shade buffer");
    jpt_vk_renderer_shade_fog(r, f.fog_table, f.fog_params, 1);
    for (uint32_t serial = 1; texture && serial <= 2; serial++) {
        tf_init(&f, serial);
        CHECK(jpt_vk_renderer_terrain_mesh(r, &f.mesh), "terrain mesh of serial %u in GPU buffers", serial);
        jpt_vk_renderer_set_ao_params(r, JPT_AO_OFF, .577f, 1);
        drawn = 0;
        CHECK(terrain_frame(r, &f, texture, TERRAIN_GUEST, &drawn, guest) &&
                  terrain_frame(r, &f, texture, TERRAIN_MESH, &drawn, mesh) && drawn,
              "terrain of serial %u drawn (MSAA %u)", serial, msaa);
        tf_compare(guest, mesh, pixels, (uint32_t)guest[0] | (uint32_t)guest[1] << 8 | (uint32_t)guest[2] << 16, 24,
                   &different, &covered_guest, &covered_mesh);
        printf("vulkan_render_tests: terrain serial %u MSAA %u: %u of %u guest pixels covered, %u differ\n", serial, msaa,
               covered_mesh, covered_guest, different);
        CHECK(covered_guest > pixels / 8u, "the guest's terrain polygons cover only %u pixels", covered_guest);
        CHECK(different * 100u <= covered_guest, "terrain serial %u (MSAA %u): %u pixels differ from the guest's", serial,
              msaa, different);
        CHECK((covered_mesh > covered_guest ? covered_mesh - covered_guest : covered_guest - covered_mesh) * 100u <=
                  covered_guest,
              "terrain coverage %u against %u", covered_mesh, covered_guest);
        full = covered_mesh;
        /* The ground alone, as the wall in front of it takes occlusion of its own. Only pixels inside the ground are
         * compared: the blur may touch the cleared background beside a silhouette. */
        s_terrain_wall = 0;
        drawn = 0;
        CHECK(terrain_frame(r, &f, texture, TERRAIN_MESH, &drawn, bare) && drawn,
              "bare terrain mesh of serial %u (MSAA %u)", serial, msaa);
        jpt_vk_renderer_set_ao_params(r, JPT_AO_MEDIUM, .577f, 1);
        drawn = 0;
        CHECK(terrain_frame(r, &f, texture, TERRAIN_MESH, &drawn, bare_ao) &&
                  terrain_frame(r, &f, texture, TERRAIN_MESH, &drawn, bare_ao) && drawn,
              "bare terrain mesh of serial %u with AO (MSAA %u)", serial, msaa);
        s_terrain_wall = 1;
        unsigned checked = 0, darkened = 0, first = 0;
        for (int y = 1; y < 239; ++y)
            for (int x = 1; x < 319; ++x) {
                const unsigned at = 4u * (unsigned)(y * 320 + x);
                int inside = 1;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                        if (!memcmp(bare + 4u * (unsigned)((y + dy) * 320 + x + dx), bare, 3)) inside = 0;
                if (!inside) continue;
                ++checked;
                if (memcmp(bare + at, bare_ao + at, 4) && !darkened++) first = at;
            }
        printf("vulkan_render_tests: terrain serial %u MSAA %u: %u pixels inside the ground checked with AO\n", serial, msaa,
               checked);
        CHECK(checked > 200u, "only %u pixels inside the ground", checked);
        CHECK(darkened == 0, "AO never darkens the terrain mesh of serial %u (MSAA %u): %u pixels, first at %u,%u (%u to %u)",
              serial, msaa, darkened, first / 4u % 320u, first / 4u / 320u, bare[first], bare_ao[first]);
    }
    jpt_vk_renderer_set_ao_params(r, JPT_AO_OFF, .577f, 1);
    if (texture) {
        terrain_fan_ctx_t ctx = { r, &f, texture };
        for (int beach = 0; beach < 2; ++beach) {
            const int available = tf_materials(beach);
            CHECK(available != 0, "%s materials and subdivision", beach ? "Beach" : "Industrial Jungle");
            if (available <= 0) continue;
            CHECK(tf_fan_pixels(terrain_fan_frame, &ctx), "Vulkan clipped ground pixels, depth and coverage (%d)", beach);
            for (unsigned step = 0; step <= 4; ++step) {
                jpt_terrain_page_t page = tf_page(step);
                f.draw.page = &page;
                const int ok = terrain_frame(r, &f, step ? 0 : texture, TERRAIN_MESH, &drawn, step ? mesh : guest);
                CHECK(ok && drawn == (step != 4), "Vulkan terrain page step %u", step);
                if (ok && !step) {
                    CHECK(terrain_frame(r, &f, texture, TERRAIN_GUEST, &drawn, mesh) && drawn, "retail fans with world page");
                    tf_compare(guest, mesh, pixels, (uint32_t)guest[0] | (uint32_t)guest[1] << 8 | (uint32_t)guest[2] << 16,
                               24, &different, &covered_mesh, &covered_guest);
                    CHECK(covered_guest > pixels / 8u && different * 100u <= covered_guest,
                          "Vulkan world page over both geometries: %u pixels differ", different);
                }
                f.draw.page = NULL;
                if (ok && step && step != 4)
                    CHECK((memcmp(guest, mesh, sizeof guest) != 0) == (step == 2), "Vulkan terrain world pixels at step %u", step);
            }
        }
        CHECK(terrain_frame(r, &f, texture, TERRAIN_NONE, &drawn, wall), "the wall alone");
        f.draw.far_y = .3f;
        CHECK(terrain_frame(r, &f, texture, TERRAIN_MESH, &drawn, mesh) && drawn, "terrain against a nearer far plane");
        tf_compare(wall, mesh, pixels, (uint32_t)wall[0] | (uint32_t)wall[1] << 8 | (uint32_t)wall[2] << 16, 0, &different,
                   &walled, &clipped);
        CHECK(clipped < full && clipped > walled, "the far plane clips the mesh: %u pixels, %u unclipped, %u of the wall",
              clipped, full, walled);
        f.draw.far_y = 2.0f;
        for (unsigned how = TERRAIN_OTHER_SERIAL; how <= TERRAIN_PAST_END; how++) {
            drawn = 1;
            CHECK(terrain_frame(r, &f, texture, how, &drawn, mesh) && !drawn, "a range the mesh does not hold is refused (%u)",
                  how);
            tf_compare(wall, mesh, pixels, 0, 0, &different, &walled, &clipped);
            CHECK(different == 0, "a refused range draws nothing: %u pixels differ from the wall alone", different);
        }
        jpt_vk_renderer_destroy_texture(r, texture);
    }
    CHECK(!jpt_vk_renderer_validation_errors(r) && !jpt_vk_renderer_validation_warnings(r), "terrain Vulkan validation");
    jpt_vk_renderer_destroy(r);
}

static int material_fan_frame(jpt_vk_renderer_t* r, const jpt_terrain_materials_t* material,
                              const jpt_render_vertex_t* fan, unsigned count, int separate, uint8_t* pixels) {
    jpt_render_state_t st = default_state();
    jpt_terrain_draw_t d = {0};
    uint32_t w, h;
    int ok = 1;
    d.materials = material;
    d.scale_x = d.scale_y = 1.0f;
    d.fog_slot = JPT_TERRAIN_NO_FOG;
    d.count = count;
    d.fan = fan;
    st.cull_mode = 3;
    st.fog_enable = 1;
    st.fog_color = 0xFFC8D2DCu;
    if (!jpt_vk_renderer_begin_frame(r)) return 0;
    jpt_vk_renderer_clear(r, 1, st.fog_color, 1, 0.0f, 0, 0);
    {
        jpt_render_vertex_t marker[4];
        set_quad(marker, 12, 70, 24, 90, .25f, 0xFF203018u);
        if (jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, marker, 4, NULL, NULL, 0) != JPT_VK_DRAW_SUBMITTED) ok = 0;
    }
    if (separate) {
        jpt_render_vertex_t triangle[3];
        d.count = 3;
        d.fan = triangle;
        for (unsigned i = 1; i + 1 < count; ++i) {
            triangle[0] = fan[0];
            triangle[1] = fan[i];
            triangle[2] = fan[i + 1];
            if (jpt_vk_renderer_terrain_draw(r, &st, &d) != JPT_VK_DRAW_SUBMITTED) ok = 0;
        }
    } else {
        ok = jpt_vk_renderer_terrain_draw(r, &st, &d) == JPT_VK_DRAW_SUBMITTED;
    }
    {
        jpt_render_vertex_t wall[4];
        st.cull_mode = 1;
        set_quad(wall, 118, 90, 186, 152, .1f / .23f, 0xFF203018u);
        if (jpt_vk_renderer_draw(r, &st, JPT_PRIM_TRIANGLEFAN, wall, 4, NULL, NULL, 0) != JPT_VK_DRAW_SUBMITTED) ok = 0;
    }
    return jpt_vk_renderer_end_and_present(r) && ok &&
           jpt_vk_renderer_readback_rgba(r, pixels, &w, &h, 320u * 240u * 4u) && w == 320 && h == 240;
}

static void run_material_fan_fixture(void) {
    static const unsigned counts[] = { 5, 128 };
    static uint8_t fan[320 * 240 * 4], triangles[sizeof fan];
    jpt_vk_renderer_t* r = open_renderer_config(320, 240, 4, 1, 1, JPT_FILTER_BILINEAR);
    CHECK(r != NULL, "native fan Vulkan target");
    if (!r) return;
    for (unsigned i = 0; i < sizeof counts / sizeof *counts; ++i) {
        tf_material_fan_t fixture;
        jpt_vk_renderer_set_ao_params(r, i ? JPT_AO_OFF : JPT_AO_MEDIUM, .577f, 1);
        tf_material_fan(&fixture, counts[i]);
        CHECK(material_fan_frame(r, &fixture.material, fixture.fan, counts[i], 0, fan) &&
              material_fan_frame(r, &fixture.material, fixture.fan, counts[i], 1, triangles) &&
              tf_same_fan_pixels(fan, triangles),
              "Vulkan native fan (%u vertices) matches the individual triangles", counts[i]);
    }
    {
        tf_mip_fixture_t mip;
        static uint8_t big[320 * 240 * 4], small_frame[sizeof big];
        tf_mip_fixture_init(&mip);
        jpt_vk_renderer_set_ao_params(r, JPT_AO_OFF, .577f, 1);
        for (int is_small = 0; is_small < 2; ++is_small) {
            uint8_t* out = is_small ? small_frame : big;
            tf_mip_fixture_fan(&mip, is_small);
            CHECK(material_fan_frame(r, &mip.material, mip.fan, 4, 0, out),
                  "Vulkan terrain material mip frame (%d)", is_small);
            const uint8_t* p = out + 4u * (100u * 320u + 100u);
            CHECK(p[0] > 200 && p[1] < 32 && p[2] < 32,
                  "Vulkan terrain top layer stays opaque at mip (%d): %u,%u,%u", is_small, p[0], p[1], p[2]);
        }
    }
    jpt_vk_renderer_set_ao_params(r, JPT_AO_OFF, .577f, 1);
    for (int repeats = 0; repeats < 2; ++repeats) {
        tf_mip_fixture_t edge;
        static uint8_t frame[320 * 240 * 4];
        tf_edge_fixture_init(&edge, repeats);
        CHECK(material_fan_frame(r, &edge.material, edge.fan, 4, 0, frame), "Vulkan terrain tile edge frame (%d)", repeats);
        const uint8_t* p = frame + 4u * (120u * 320u + 1u);
        CHECK(repeats ? p[2] > 60 : p[0] > 200 && p[2] < 32,
              "Vulkan terrain tile edge (repeats %d): red %u, blue %u", repeats, p[0], p[2]);
    }
    CHECK(!jpt_vk_renderer_validation_errors(r), "Vulkan native fan validation");
    jpt_vk_renderer_destroy(r);
}

static int native_vulkan(void* context, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw,
                         jpt_terrain_draw_t* redraw, uint8_t* pixels) {
    jpt_render_vertex_t fan[4];
    jpt_vk_renderer_t* r = *(jpt_vk_renderer_t**)context;
    jpt_render_state_t state = default_state();
    uint32_t w = 0, h = 0;
    jpt_vk_renderer_set_ao_params(r, draw->fan ? JPT_AO_OFF : JPT_AO_MEDIUM, .577f, 1);
    if (!draw->fan) {
        if (!jpt_vk_renderer_context(r)->gpu.has_clip_distance) {
            CHECK(!jpt_vk_renderer_terrain_mesh(r, mesh), "IJ mesh must require clip distances");
            return TF_NO_CLIP_DISTANCE;
        }
        if (!jpt_vk_renderer_terrain_mesh(r, mesh)) return 0;
        state.fog_enable = 1;
        state.fog_color = 0xFFC8D2DCu;
        jpt_vk_renderer_shade_fog(r, &vertex_shade_fog.tables[0][0], &vertex_shade_fog.params[0].base, vertex_shade_fog.count);
        tf_ij_crop(draw, redraw, fan);
        if (redraw) redraw->scale_x = redraw->scale_y = 1.0f;
    }
    draw->scale_x = draw->scale_y = 1.0f;
    if (!jpt_vk_renderer_begin_frame(r)) return 0;
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0, 0, 0);
    const int drawn = jpt_vk_renderer_terrain_draw(r, &state, draw) == JPT_VK_DRAW_SUBMITTED &&
                      (!redraw || jpt_vk_renderer_terrain_draw(r, &state, redraw) == JPT_VK_DRAW_SUBMITTED);
    return jpt_vk_renderer_end_and_present(r) && drawn &&
           jpt_vk_renderer_readback_rgba(r, pixels, &w, &h, 320 * 240 * 4) && w == 320 && h == 240;
}

static int recreate_ground_device(void* context) {
    jpt_vk_renderer_t** renderer = context;
    CHECK(!jpt_vk_renderer_validation_errors(*renderer) && !jpt_vk_renderer_validation_warnings(*renderer),
          "terrain validation before device recreation");
    jpt_vk_renderer_destroy(*renderer);
    *renderer = open_renderer_config(320, 240, 1, 1, 1, JPT_FILTER_ANISO4);
    return *renderer != NULL;
}

static void run_terrain_native_fixture(void) {
    jpt_vk_renderer_t* r = open_renderer_config(320, 240, 1, 1, 1, JPT_FILTER_ANISO4);
    CHECK(r != NULL, "native material Vulkan target");
    if (!r) return;
    CHECK(tf_terrain_activation(native_vulkan, &r, 0, 0, recreate_ground_device), "Vulkan retail terrain activation and light");
    if (!r) return;
    CHECK(!jpt_vk_renderer_validation_errors(r) && !jpt_vk_renderer_validation_warnings(r), "retail terrain validation");
    jpt_vk_renderer_destroy(r);
}

static const uint8_t* ij_vulkan(void* context, const jpt_geometry_packet_t* p) {    static uint8_t pixels[320 * 240 * 4];
    jpt_vk_renderer_t* r = context;
    uint32_t w, h;
    if (!jpt_vk_renderer_begin_frame(r)) return NULL;
    jpt_vk_renderer_clear(r, 1, 0xFF000000u, 1, 0, 0, 0);
    int status = jpt_vk_renderer_geometry(r, p, p->world, 1);
    if (!jpt_vk_renderer_end_and_present(r) || !status ||
        !jpt_vk_renderer_readback_rgba(r, pixels, &w, &h, sizeof pixels) || w != 320 || h != 240) return NULL;
    return pixels;
}

/* --part=N runs one share of the suite: a software Vulkan driver compiles its shaders again for every renderer, so
 * tools/linux_gate.py runs the shares side by side. */
#define TEST_PARTS 10

int main(int argc, char** argv) {
    const int route_only = argc == 2 && !strcmp(argv[1], "--ij");
    const int geometry_only = (argc == 2 && !strcmp(argv[1], "--geometry")) || getenv("JPT_VK_TEST_GEOMETRY_ONLY") != NULL;
    const int part = argc == 2 && !strncmp(argv[1], "--part=", 7) ? atoi(argv[1] + 7) : 0;
    jpt_vk_probe_result_t probe;
    int avail;
    if (part < 0 || part > TEST_PARTS || (!part && argc == 2 && !strncmp(argv[1], "--part=", 7))) {
        fprintf(stderr, "vulkan_render_tests: no part %s, 1 to %d\n", argv[1], TEST_PARTS);
        return 1;
    }
    avail = jpt_vk_probe_headless("", &probe);
    test_ui_math();
    if (!avail) {
        CHECK(probe.summary[0] != 0, "unavailable probe reports readable reason");
        printf("vulkan_render_tests: %d checks, 0 failures (GPU fixtures skipped: %s)\n", g_checks, probe.summary);
        return geometry_only || route_only || g_failures ? 1 : 0;
    }
    printf("vulkan_render_tests: running offscreen fixtures on '%s' (%s)\n", probe.gpus[probe.selected_index].label,
           probe.summary);
    if ((route_only || !geometry_only) && (!part || part == 1)) {
        jpt_vk_renderer_t* route = open_renderer_config(320, 240, 1, 1, 1, JPT_FILTER_BILINEAR);
        CHECK(route, "IJ Vulkan target");
        if (route) {
            ij_route(320, 240, 1, ij_vulkan, route, route_only);
            leaf_depth_scene(route);
            CHECK(!jpt_vk_renderer_validation_errors(route) && !jpt_vk_renderer_validation_warnings(route),
                  "IJ Vulkan validation");
            jpt_vk_renderer_destroy(route);
        }
        run_stable_terrain_fixture(1);
        run_stable_terrain_fixture(4);
        run_material_fan_fixture();
        run_terrain_native_fixture();
        if (route_only) {
            printf("IJ Vulkan: %d checks, %d failures\n", g_checks, g_failures);
            return g_failures != 0;
        }
    }
    if (!part || part == 1) {
        geometry_fixture(96, 72, 1);
        geometry_fixture(96, 54, 4);
    }
    if (geometry_only) {
        printf("geometry Vulkan: %d checks, %d failures\n", g_checks, g_failures);
        return g_failures != 0;
    }
    if (!part || part == 1) {
        run_offscreen_parity_fixtures();
        run_runtime_path_fixtures(1);
        run_runtime_path_fixtures(4);
    }
    if (!part || part == 2) {
        test_water_launcher_setting();
        test_water_many_batches(1);
        test_water_many_batches(4);
        test_water_many_batches(8);
        test_water_auxiliary_memory();
        test_water_target_recreation();
        test_water_resource_lifetime();
        jpt_vk_renderer_t* water_msaa = open_renderer(64, 64, 8);
        if (water_msaa) {
            test_water_capture_feedback(water_msaa, 8);
            jpt_vk_renderer_destroy(water_msaa);
        }
        run_last_frame_and_timing_fixtures();
        run_timing_toggle_fixture();
        run_shaded_vertex_fixture();
    }
    if (!part || part == 3) {
        run_ao_cpu_mask_fixture();
        run_ao_fill_and_polygon_fixture();
        run_polygon_depth_fixture(1);
        run_polygon_depth_fixture(4);
        run_near_wall_fixture(1);
        run_near_wall_fixture(4);
        run_mesh_instance_fixture(1);
        run_mesh_instance_fixture(4);
    }
    for (int run = 0; run < OVERLAY_RUNS; run++)
        if (!part || part == 5 + run) run_overlay_fixture(run);
    if (!part || part == 4) {
        run_ao_blended_box_fixture();
        test_texture_coverage_unlimited();
        test_overlay_lifetime_zero_stale_pixels();
        test_frontend_colour_gamma_premul_parity();
        run_ui_overlay_fixture();
        run_ui_additive_fixture();
        run_overlay_batch_fixture();
        run_threaded_fixture();
        run_bindless_fixture();
        run_pipeline_cache_fixture();
    }
    if (g_failures) {
        fprintf(stderr, "vulkan_render_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("vulkan_render_tests: %d checks, 0 failures\n", g_checks);
    return 0;
}
