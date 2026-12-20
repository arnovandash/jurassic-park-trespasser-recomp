#include "linux_vulkan.h"
#include "host_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_video.h>

#include "debug_menu_panel.h"
#include "jpt_display.h"
#include "jpt_level_session.h"
#include "jpt_present_policy.h"
#include "linux_d3d.h"
#include "linux_display.h"
#include "linux_log.h"
#include "linux_overlay.h"
#include "linux_replay.h"
#include "linux_video_subtitles.h"
#include "video_hd_platform.h"
#include "frame_metrics.h"
#include "frame_pacing.h"
#include "render_queue_metrics.h"
#include "perf_sections.h"
#include "jpt_perf_policy.h"
#include "resource_workers.h"
#include "texture_gpu_policy.h"
#include "vk_context.h"
#include "vk_renderer.h"

/* Windows AMD64 presents with Direct3D 11 as the x86 host does (linux_d3d11.c); Linux has Vulkan and Software. */
#ifdef JPT_LX_D3D11
#include "linux_d3d11.h"
#define D3D11_BUILT 1
#else
#define D3D11_BUILT 0
#endif

typedef struct {
    int configured;
    jpt_config_t cfg;
    jpt_perf_policy_t perf;
    char env_renderer[32];
    char cli_renderer[32];
    char cli_gpu[JPT_GPU_LABEL_MAX];
    char cache_path[512];
    jpt_renderer_decision_t decision;
    char notice[512];
    int active;
    int d3d11; /* the active GPU presenter is Direct3D 11, not Vulkan */
    int offscreen;

    jpt_vk_renderer_t* renderer;
    int scene_begun;
    unsigned generation;
    uint32_t win_w, win_h;
    uint32_t rt_w, rt_h;
    uint32_t legacy_w, legacy_h;
    unsigned long long frames;
    int fullscreen;
    uint8_t* frame_rgba;
    size_t frame_rgba_cap;
    uint8_t* subtitle_rgba;
    size_t subtitle_cap;
    jpt_rq_stats_t rq_fed;
    struct SDL_Window* window;
} lx_vk_state_t;

static lx_vk_state_t g_vk;
static uint16_t s_gamma[768];
static int s_gamma_set;
static const jpt_vk_renderer_t* s_gamma_renderer;

static double lx_display_refresh_hz(void) {
    const SDL_DisplayMode* mode;
    SDL_DisplayID display;
    if (!g_vk.window) return 0.0;
    display = SDL_GetDisplayForWindow(g_vk.window);
    mode = display ? SDL_GetCurrentDisplayMode(display) : NULL;
    return mode && mode->refresh_rate > 0.0f ? (double)mode->refresh_rate : 0.0;
}

static const lx_gpu_ops_t k_gpu_ops;

/* The Linux host times frames when it presents them (linux_screen.c); a frame the render thread executed adds its
 * Present time and counts as rendered. */
static void queued_frame_presented(void* user, const jpt_vk_presented_t* p) {
    (void)user;
    fm_frame_rendered();
    if (p->presented) fm_note_present(p->present_ms);
}

static void vk_log_bridge(const char* msg, void* user) {
    (void)user;
    if (msg && msg[0]) lx_log("vulkan", "%s", msg);
}

void lx_vk_set_cli_overrides(const char* renderer_opt, const char* gpu_opt) {
    if (renderer_opt && renderer_opt[0]) snprintf(g_vk.cli_renderer, sizeof g_vk.cli_renderer, "%s", renderer_opt);
    else g_vk.cli_renderer[0] = 0;
    if (gpu_opt && gpu_opt[0]) snprintf(g_vk.cli_gpu, sizeof g_vk.cli_gpu, "%s", gpu_opt);
    else g_vk.cli_gpu[0] = 0;
}

void lx_vk_set_env_renderer(const char* renderer_env) {
    if (renderer_env && renderer_env[0]) snprintf(g_vk.env_renderer, sizeof g_vk.env_renderer, "%s", renderer_env);
    else g_vk.env_renderer[0] = 0;
}

void lx_vk_configure(const jpt_config_t* cfg, const char* cache_dir) {
    jpt_renderer_selection_t rsel;
    jpt_renderer_t req = JPT_RENDERER_AUTO;
    jpt_vk_probe_result_t probe;
    const char* gpu_req = "";

    if (cfg) g_vk.cfg = *cfg;
    else jpt_config_defaults(&g_vk.cfg);
    {
        jpt_perf_request_t request;
        char line[512];
        memset(&request, 0, sizeof request);
        request.requested = g_vk.cfg.performance_optimizations;
        request.renderer = g_vk.cfg.renderer;
        request.is_windows = HOS_IS_WINDOWS;
        request.force_threaded = g_vk.cfg.force_threaded;
        request.force_frame_queue = g_vk.cfg.force_frame_queue;
        request.force_low_latency = g_vk.cfg.force_low_latency;
        request.force_shader_cache = g_vk.cfg.force_shader_cache;
        request.force_bindless = g_vk.cfg.force_bindless;
        jpt_perf_policy_decide(&request, &g_vk.perf);
        jpt_perf_policy_describe(&request, &g_vk.perf, line, sizeof line);
        lx_log("settings", "%s; World Detail %s", line, jpt_world_detail_keys[g_vk.cfg.world_detail]);
    }
    frame_pacing_configure(g_vk.cfg.fps_limit, g_vk.cfg.vsync);
    frame_pacing_set_refresh_source(lx_display_refresh_hz);

    jpt_renderer_select_request(g_vk.cfg.renderer_from_ini, (jpt_renderer_t)g_vk.cfg.renderer, g_vk.env_renderer,
                                g_vk.cli_renderer, &rsel);
    jpt_config_apply(&g_vk.cfg, JPT_KEY_RENDERER, jpt_renderer_key(rsel.requested));
    if (g_vk.cli_gpu[0]) jpt_config_apply(&g_vk.cfg, JPT_KEY_GRAPHICS_CARD, g_vk.cli_gpu);

    lx_log("Linux settings",
           "renderer selection: ini=%s, env(TRESPASSER_RENDERER)=%s%s, cli=%s -> requested=%s (source=%s)",
           rsel.ini_present ? jpt_renderer_key(rsel.ini_value) : "unset",
           rsel.env_present ? g_vk.env_renderer : "unset",
           rsel.env_present ? (!rsel.env_valid ? " [invalid, ignored]"
                                               : (rsel.env_ignored ? " [ignored]" : ""))
                            : "",
           rsel.cli_present ? g_vk.cli_renderer : "unset", jpt_renderer_key(rsel.requested),
           jpt_renderer_source_name(rsel.source));

    req = rsel.requested;
    gpu_req = g_vk.cfg.graphics_card;

    if (cache_dir && cache_dir[0] && g_vk.perf.shader_cache)
        snprintf(g_vk.cache_path, sizeof g_vk.cache_path, "%s/vulkan_pipeline.cache", cache_dir);
    else
        g_vk.cache_path[0] = 0;

    memset(&probe, 0, sizeof probe);
    /* As on the x86 host, Vulkan is probed on Windows only when it was asked for. */
    const int d3d11_built = HOS_IS_WINDOWS && D3D11_BUILT;
    int vk_ok = (req == JPT_RENDERER_SOFTWARE || (d3d11_built && req != JPT_RENDERER_VULKAN))
                    ? 0
                    : jpt_vk_probe_headless(gpu_req, &probe);
    jpt_renderer_resolve_policy(req, HOS_IS_WINDOWS, d3d11_built, vk_ok, probe.summary, &g_vk.decision);
    g_vk.d3d11 = g_vk.decision.chosen == JPT_RENDERER_D3D11;
    g_vk.active = g_vk.d3d11 || g_vk.decision.chosen == JPT_RENDERER_VULKAN;
    g_vk.configured = 1;
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        lx_d3d11_configure(&g_vk.cfg, &g_vk.perf, cache_dir);
        lx_d3d_set_gpu(lx_d3d11_gpu());
    } else
#endif
    {
        /* Without clip distances the meshes stay with the processor, and World Detail must know. */
        static lx_gpu_ops_t ops;
        ops = k_gpu_ops;
        if (probe.selected_index >= 0 && !probe.gpus[probe.selected_index].has_clip_distance) ops.mesh_draw = NULL;
        lx_d3d_set_gpu(g_vk.active ? &ops : NULL);
    }
    if (g_vk.active && g_vk.perf.workers && !rw_pool()) {
        if (rw_start(0))
            lx_log("renderer", "shader compilation and pipeline prewarming: %u worker threads (%u logical processors)",
                   rw_threads(), jpt_wp_logical_processors());
        else
            lx_log("renderer", "shader compilation and pipeline prewarming: no worker thread could start; done on the "
                   "game thread");
        fm_set_resource_workers(rw_threads());
    }

    lx_log("renderer", "requested=%s chosen=%s%s (%s)", jpt_renderer_key(g_vk.decision.requested),
           jpt_renderer_key(g_vk.decision.chosen), g_vk.decision.fallback ? " [fallback]" : "", g_vk.decision.reason);
    g_vk.notice[0] = 0;
    if (req != JPT_RENDERER_SOFTWARE && g_vk.decision.chosen == JPT_RENDERER_SOFTWARE)
        snprintf(g_vk.notice, sizeof g_vk.notice, "Vulkan could not start: %s. The game runs with the Software renderer.",
                 probe.summary[0] ? probe.summary : g_vk.decision.reason);
}

const char* lx_vk_graphics_notice(void) { return g_vk.notice; }

int lx_vk_active(void) { return g_vk.active; }

int lx_vk_uses_vulkan(void) { return g_vk.active && !g_vk.d3d11; }

const jpt_renderer_decision_t* lx_vk_decision(void) { return &g_vk.decision; }

void lx_vk_card_name(char* out, size_t cap) {
    if (!cap) return;
    snprintf(out, cap, "%s", g_vk.active ? "an unknown card" : "the processor");
    if (!g_vk.active) return;
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        lx_d3d11_card_name(out, cap);
        return;
    }
#endif
    if (g_vk.renderer) snprintf(out, cap, "%s", jpt_vk_renderer_context(g_vk.renderer)->gpu.name);
}

static jpt_size_t render_box(uint32_t width, uint32_t height) {
    return lx_display_box(&g_vk.cfg, (int)width, (int)height);
}

void lx_vk_window_failed(const char* why) {
    const char* name = g_vk.d3d11 ? "Direct3D 11" : "Vulkan";
    lx_replay_wait();
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) lx_d3d11_window_failed();
#endif
    g_vk.active = 0;
    g_vk.d3d11 = 0;
    lx_overlay_set_gpu_panel(0);
    lx_d3d_set_gpu(NULL);
    g_vk.decision.chosen = JPT_RENDERER_SOFTWARE;
    g_vk.decision.fallback = 1;
    snprintf(g_vk.decision.reason, sizeof g_vk.decision.reason, "%s window init failed: %s", name, why);
    snprintf(g_vk.notice, sizeof g_vk.notice, "%s could not start: %s. The game runs with the Software renderer.", name, why);
}

/* JPT_VULKAN_CPU_OVERLAY=1 keeps the host's HUD and menus on the CPU, as the 32-bit host (vk_win_renderer.c). */
static int gpu_ui_wanted(void) {
    const char* cpu = getenv("JPT_VULKAN_CPU_OVERLAY");
    return !(cpu && cpu[0] && cpu[0] != '0');
}

int lx_vk_attach_window(struct SDL_Window* window, uint32_t width, uint32_t height, int fullscreen) {
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };

    lx_replay_wait();
    if (!g_vk.active || !window) return 0;
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        g_vk.window = window;
        g_vk.win_w = width;
        g_vk.win_h = height;
        g_vk.fullscreen = fullscreen ? 1 : 0;
        if (lx_d3d11_attach(window, width, height, err, sizeof err)) return 1;
        lx_log("d3d11", "Direct3D 11 window initialization failed (%s); falling back to Software", err);
        lx_vk_window_failed(err);
        return 0;
    }
#endif
    if (g_vk.renderer) jpt_vk_renderer_destroy(g_vk.renderer);
    g_vk.generation++;
    g_vk.scene_begun = 0;

    memset(&desc, 0, sizeof desc);
    desc.window = window;
    g_vk.window = window;
    desc.gpu_request = g_vk.cfg.graphics_card;
    desc.cache_path = g_vk.cache_path[0] ? g_vk.cache_path : NULL;
    desc.workers = rw_pool();
    desc.bindless = g_vk.perf.bindless;
    desc.log_fn = vk_log_bridge;

    jpt_size_t box = render_box(width, height);
    desc.cfg.guest_w = 640;
    desc.cfg.guest_h = 480;
    desc.cfg.internal_w = (uint32_t)(box.width > 0 ? box.width : (int)width);
    desc.cfg.internal_h = (uint32_t)(box.height > 0 ? box.height : (int)height);
    desc.cfg.window_w = width;
    desc.cfg.window_h = height;
    desc.cfg.aspect_idx = g_vk.cfg.aspect;
    desc.cfg.stretch = g_vk.cfg.stretch;
    desc.cfg.vsync = g_vk.cfg.vsync;
    desc.cfg.msaa = g_vk.cfg.msaa ? g_vk.cfg.msaa : 1u;
    desc.cfg.texture_filter = g_vk.cfg.texture_filter;
    desc.cfg.ao_level = g_vk.cfg.ambient_occlusion;
    desc.cfg.water_refraction = lx_d3d_water_enabled();
    desc.cfg.enhanced_sky = g_vk.cfg.enhanced_sky;
    desc.cfg.fov_degrees = g_vk.cfg.fov;

    g_vk.renderer = jpt_vk_renderer_create(&desc, err, sizeof err);
    if (!g_vk.renderer) {
        lx_log("vulkan", "Vulkan window initialization failed (%s); falling back to Software", err);
        lx_vk_window_failed(err);
        return 0;
    }

    if (g_vk.perf.threaded) {
        int threaded = jpt_vk_renderer_set_threading(g_vk.renderer, 1, queued_frame_presented, NULL);
        jpt_vk_renderer_queue_stats(g_vk.renderer, &g_vk.rq_fed);
        fm_set_render_thread(threaded && g_vk.rq_fed.fallback == JPT_RQ_FALLBACK_NONE);
        lx_log("vulkan", "threaded rendering: %s; one frame queued for the render thread at most (two frame slots)",
               threaded ? (g_vk.rq_fed.fallback == JPT_RQ_FALLBACK_NONE ? "render thread running" : jpt_rq_fallback_name(g_vk.rq_fed.fallback))
                        : "could not start");
    }
    g_vk.rt_w = desc.cfg.internal_w;
    g_vk.rt_h = desc.cfg.internal_h;
    g_vk.win_w = width;
    g_vk.win_h = height;
    g_vk.fullscreen = fullscreen ? 1 : 0;
    jpt_vk_renderer_set_present_options(g_vk.renderer, g_vk.cfg.vsync, g_vk.fullscreen, g_vk.cfg.stretch);
    lx_overlay_set_gpu_panel(gpu_ui_wanted());
    lx_log("vulkan", "host overlay mode %s", gpu_ui_wanted() ? "gpu (Dear ImGui draw lists)" : "cpu (JPT_VULKAN_CPU_OVERLAY)");
    return 1;
}

void lx_vk_on_resize(uint32_t width, uint32_t height) {
    lx_replay_wait();
    if (width && height) {
        g_vk.win_w = width;
        g_vk.win_h = height;
    }
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) lx_d3d11_on_resize(width, height);
#endif
    if (g_vk.renderer) jpt_vk_renderer_on_resize(g_vk.renderer, width, height);
}

void lx_vk_set_fullscreen(int fullscreen) {
    lx_replay_wait();
    g_vk.fullscreen = fullscreen ? 1 : 0;
    if (g_vk.renderer) jpt_vk_renderer_set_present_options(g_vk.renderer, g_vk.cfg.vsync, g_vk.fullscreen, g_vk.cfg.stretch);
}

static void convert_lx_frame_rgba(const lx_frame_t* f) {
    size_t need = (size_t)f->width * (size_t)f->height * 4u;
    if (need > g_vk.frame_rgba_cap) {
        uint8_t* grown = (uint8_t*)realloc(g_vk.frame_rgba, need);
        if (!grown) return;
        g_vk.frame_rgba = grown;
        g_vk.frame_rgba_cap = need;
    }
    const uint8_t* src = (const uint8_t*)f->pixels;
    for (int y = 0; y < f->height; y++) {
        const uint8_t* row = src + (size_t)y * (size_t)f->pitch;
        uint8_t* dst = g_vk.frame_rgba + (size_t)y * (size_t)f->width * 4u;
        if (f->format == LX_PF_RGB565) {
            for (int x = 0; x < f->width; x++) {
                uint16_t p = (uint16_t)(row[x * 2] | (row[x * 2 + 1] << 8));
                uint32_t r5 = (p >> 11) & 31u, g6 = (p >> 5) & 63u, b5 = p & 31u;
                dst[x * 4 + 0] = (uint8_t)((r5 << 3) | (r5 >> 2));
                dst[x * 4 + 1] = (uint8_t)((g6 << 2) | (g6 >> 4));
                dst[x * 4 + 2] = (uint8_t)((b5 << 3) | (b5 >> 2));
                dst[x * 4 + 3] = 255;
            }
        } else {
            for (int x = 0; x < f->width; x++) {
                dst[x * 4 + 0] = row[x * 4 + 2];
                dst[x * 4 + 1] = row[x * 4 + 1];
                dst[x * 4 + 2] = row[x * 4 + 0];
                dst[x * 4 + 3] = 255;
            }
        }
    }
}

static int open_frame(void) {
    if (!g_vk.renderer || jpt_vk_renderer_is_device_lost(g_vk.renderer)) return 0;
    if (!g_vk.scene_begun && jpt_vk_renderer_begin_frame(g_vk.renderer)) g_vk.scene_begun = 1;
    return g_vk.scene_begun;
}

static uint64_t grew(uint64_t now, uint64_t before) { return now > before ? now - before : 0u; }
static double grew_ms(double now, double before) { return now > before ? now - before : 0.0; }

/* The renderer's cumulative counters since the last presented frame; a new renderer starts from zero. */
static void feed_frame_metrics(void) {
    static jpt_vk_renderer_stats_t prev;
    static const jpt_vk_renderer_t* owner;
    jpt_vk_renderer_stats_t now;
    if (owner != g_vk.renderer) {
        memset(&prev, 0, sizeof prev);
        owner = g_vk.renderer;
    }
    memset(&now, 0, sizeof now);
    jpt_vk_renderer_get_stats(g_vk.renderer, &now);
    fm_count(FM_DRAW_CALLS, grew(now.draw_calls_requested, prev.draw_calls_requested));
    fm_count(FM_BATCHES, grew(now.draw_calls_recorded, prev.draw_calls_recorded));
    fm_count(FM_UPLOADS, grew(now.texture_updates, prev.texture_updates));
    fm_count(FM_UPLOAD_BYTES, grew(now.texture_upload_bytes, prev.texture_upload_bytes));
    fm_count(FM_GPU_TEXTURES_CREATED, grew(now.textures_created, prev.textures_created));
    fm_count(FM_READBACKS, grew(now.scene_readbacks, prev.scene_readbacks) + grew(now.last_frame_readbacks, prev.last_frame_readbacks));
    fm_count(FM_READBACK_BYTES, grew(now.scene_readback_pixels, prev.scene_readback_pixels) * 2u);
    fm_count(FM_COPIES, grew(now.last_frame_copies, prev.last_frame_copies) + grew(now.msaa_resolves, prev.msaa_resolves));
    fm_count(FM_COPY_BYTES, grew(now.copy_bytes_history, prev.copy_bytes_history) +
                                grew(now.copy_bytes_resolve, prev.copy_bytes_resolve));
    fm_count(FM_COPY_HISTORY_BYTES, grew(now.copy_bytes_history, prev.copy_bytes_history));
    fm_count(FM_COPY_WATER_BYTES, 0);
    fm_count(FM_COPY_RESOLVE_BYTES, grew(now.copy_bytes_resolve, prev.copy_bytes_resolve));
    fm_count(FM_PIPELINE_HITS, grew(now.pipeline_cache_hits, prev.pipeline_cache_hits));
    fm_count(FM_PIPELINE_MISSES, grew(now.pipelines_created, prev.pipelines_created));
    fm_count(FM_SHADER_BUILDS, grew(now.pipelines_created, prev.pipelines_created));
    fm_count(FM_FIRST_USE_BUILDS, grew(now.pipelines_first_use, prev.pipelines_first_use));
    fm_time(FM_T_FIRST_USE_BUILD, grew_ms(now.first_use_ms, prev.first_use_ms));
    fm_time(FM_T_SUBMIT, grew_ms(now.cpu_draw_ms, prev.cpu_draw_ms) + grew_ms(now.cpu_submit_ms, prev.cpu_submit_ms));
    fm_time(FM_T_UPLOAD, grew_ms(now.cpu_upload_ms, prev.cpu_upload_ms));
    fm_time(FM_T_READBACK, grew_ms(now.cpu_readback_ms, prev.cpu_readback_ms));
    fm_time(FM_T_SYNC, grew_ms(now.cpu_sync_ms, prev.cpu_sync_ms));
    fm_note_swap_wait(grew_ms(now.cpu_acquire_ms, prev.cpu_acquire_ms));
    if (now.gpu_samples > prev.gpu_samples) {
        double n = (double)(now.gpu_samples - prev.gpu_samples);
        fm_gpu_sample(grew_ms(now.gpu_total_ms, prev.gpu_total_ms) / n);
        fm_gpu_elapsed_sample(grew_ms(now.gpu_elapsed_ms, prev.gpu_elapsed_ms) / n);
        fm_gpu_stage_sample_sums(grew_ms(now.gpu_scene_ms, prev.gpu_scene_ms), grew_ms(now.gpu_post_ms, prev.gpu_post_ms),
                                 grew_ms(now.gpu_ao_ms, prev.gpu_ao_ms),
                                 grew_ms(now.gpu_layers_ms, prev.gpu_layers_ms) + grew_ms(now.gpu_present_ms, prev.gpu_present_ms), n);
    }
    prev = now;
}

static void latency_wait(void) {
    if (g_vk.renderer) jpt_vk_renderer_latency_wait(g_vk.renderer);
}

static void close_frame(int scene) {
    int64_t start = perf_section_begin();
    int queued = jpt_vk_renderer_threaded(g_vk.renderer), ok;
    if (!queued) fm_frame_rendered();
    jpt_vk_renderer_set_timings(g_vk.renderer, fm_detail());
    const unsigned world = jpt_session_world_generation();
    const int geometry = jpt_geometry_enabled();
    const jpt_geometry_packet_t* packet = geometry ? jpt_geometry_consume(world, g_vk.generation) : NULL;
    if (jpt_vk_renderer_geometry(g_vk.renderer, scene ? packet : NULL, world, geometry) == 2 && jpt_geometry_uploaded()) {
        lx_log("geometry", "Vulkan uploaded mesh %08X, world %u (cached across frames)", packet->mesh, world);
    }
    ok = jpt_vk_renderer_end_and_present(g_vk.renderer);
    if (ok && !queued) fm_note_present(perf_section_ms(start, perf_section_begin()));
    if (queued) {
        jpt_rq_stats_t now;
        jpt_vk_renderer_poll(g_vk.renderer);
        jpt_vk_renderer_queue_stats(g_vk.renderer, &now);
        fm_note_queue_depth((unsigned)(now.packets - now.frames_async - now.frames_sync));
        rq_metrics_feed(&now, &g_vk.rq_fed);
    }
    feed_frame_metrics();
    g_vk.scene_begun = 0;
    g_vk.frames++;
    if (ok) frame_pacing_end_frame(g_vk.perf.low_latency ? latency_wait : NULL);
}

void lx_vk_set_gamma_ramp(const uint16_t* ramp) {
    lx_replay_wait();
    memcpy(s_gamma, ramp, sizeof s_gamma);
    s_gamma_set = 1;
    s_gamma_renderer = NULL;
}

static void apply_gamma(void) {
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        if (s_gamma_set) lx_d3d11_set_gamma(s_gamma);
        return;
    }
#endif
    if (s_gamma_set && g_vk.renderer && s_gamma_renderer != g_vk.renderer) {
        jpt_vk_renderer_set_gamma_ramp(g_vk.renderer, s_gamma, s_gamma + 256, s_gamma + 512);
        s_gamma_renderer = g_vk.renderer;
    }
}

lx_view_t lx_vk_view(int w, int h, int scene) {
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) return lx_d3d11_view(w, h, scene);
#endif
    (void)scene;
    return lx_present_view((int)g_vk.win_w, (int)g_vk.win_h, w, h, g_vk.cfg.stretch);
}

static void view_rect(int w, int h, float rect[4]) {
    const lx_view_t view = lx_present_view((int)g_vk.win_w, (int)g_vk.win_h, w, h, g_vk.cfg.stretch);
    rect[0] = (float)view.x / (float)g_vk.win_w;
    rect[1] = (float)view.y / (float)g_vk.win_h;
    rect[2] = (float)(view.x + view.w) / (float)g_vk.win_w;
    rect[3] = (float)(view.y + view.h) / (float)g_vk.win_h;
}

static void submit_overlay(const uint8_t* overlay, int overlay_w, int overlay_h, int w, int h) {
    float rect[4];
    jpt_vk_layer_opts_t opts = { 1, 2, 0, 0, NULL, 1 };
    if (!overlay || overlay_w <= 0 || overlay_h <= 0 || !g_vk.win_w || !g_vk.win_h) {
        jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_HOST_OVERLAYS);
        return;
    }
    view_rect(w, h, rect);
    opts.norm_rect = rect;
    jpt_vk_renderer_submit_layer_ex(g_vk.renderer, JPT_LAYER_HOST_OVERLAYS, overlay, (uint32_t)overlay_w, (uint32_t)overlay_h, &opts);
}

/* The HUD, the menus and the counter as Dear ImGui's draw lists over the picture's view, as vk_win_renderer.c
 * submit_host_overlays; the CPU layer takes them over from the next frame if the GPU refuses. */
static void submit_panel(int w, int h) {
    const lx_view_t view = lx_present_view((int)g_vk.win_w, (int)g_vk.win_h, w, h, g_vk.cfg.stretch);
    dmp_gpu_draw_t gd;
    jpt_vk_ui_draw_t ud;
    float rect[4];
    if (!lx_overlay_panel_due() || view.w <= 0 || view.h <= 0) {
        jpt_vk_renderer_clear_ui(g_vk.renderer);
        return;
    }
    memset(&gd, 0, sizeof gd);
    if (!lx_overlay_build_panel_gpu(&gd, view.w, view.h)) {
        jpt_vk_renderer_clear_ui(g_vk.renderer);
        return;
    }
    view_rect(w, h, rect);
    memset(&ud, 0, sizeof ud);
    memcpy(ud.display_pos, gd.display_pos, sizeof ud.display_pos);
    memcpy(ud.display_size, gd.display_size, sizeof ud.display_size);
    ud.target_w = gd.target_w;
    ud.target_h = gd.target_h;
    ud.vertices = gd.vertices;
    ud.vertex_count = gd.vertex_count;
    ud.indices = gd.indices;
    ud.index_count = gd.index_count;
    ud.cmds = (const jpt_vk_ui_cmd_t*)gd.cmds;
    ud.cmd_count = gd.cmd_count;
    ud.textures = (const jpt_vk_ui_texture_t*)gd.textures;
    ud.texture_count = gd.texture_count;
    ud.area = rect;
    if (jpt_vk_renderer_submit_ui(g_vk.renderer, &ud)) return;
    lx_log("vulkan", "host overlay mode cpu: the GPU did not take the overlay's draw lists");
    lx_overlay_set_gpu_panel(0);
}

/* The picture in its own shape inside the whole window (as the SDL renderer shows it), whatever shape the 3D target has. */
void lx_vk_present_frame(const lx_frame_t* frame) {
    static const uint8_t black[4] = { 0, 0, 0, 255 };
    jpt_vk_layer_opts_t opts = { 1, 0, 0, 0, NULL, 1 };
    float rect[4];
    lx_replay_wait();
    apply_gamma();
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        lx_d3d11_present_frame(frame);
        return;
    }
#endif
    if (!frame || !frame->pixels || frame->width <= 0 || frame->height <= 0 || !open_frame()) return;
    jpt_vk_renderer_set_present_options(g_vk.renderer, g_vk.cfg.vsync, g_vk.fullscreen, 1);
    jpt_vk_renderer_set_ao_params(g_vk.renderer, JPT_AO_OFF, 0.0f, 0);
    submit_overlay(frame->overlay, frame->overlay_w, frame->overlay_h, frame->width, frame->height);
    submit_panel(frame->width, frame->height);
    jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_VIDEO_SUBTITLES);
    convert_lx_frame_rgba(frame);
    if (g_vk.frame_rgba) {
        view_rect(frame->width, frame->height, rect);
        jpt_vk_renderer_submit_layer_ex(g_vk.renderer, JPT_LAYER_VIDEO, black, 1, 1, &opts);
        opts.norm_rect = rect;
        opts.apply_gamma = 1;
        jpt_vk_renderer_submit_layer_ex(g_vk.renderer, JPT_LAYER_FRONTEND_HD, g_vk.frame_rgba, (uint32_t)frame->width,
                                        (uint32_t)frame->height, &opts);
    }
    close_frame(0);
}

int lx_vk_video_output(int* width, int* height) {
    lx_replay_wait();
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        lx_d3d11_window_size(width, height);
        return *width > 0 && *height > 0;
    }
#endif
    *width = (int)g_vk.win_w, *height = (int)g_vk.win_h;
    return g_vk.renderer && *width > 0 && *height > 0;
}

static void submit_subtitle(const uint32_t* bgra, int x, int y, int w, int h) {
    const size_t pixels = bgra && w > 0 && h > 0 ? (size_t)w * (size_t)h : 0;
    jpt_vk_layer_opts_t opts = { 1, 2, 0, 0, NULL, 1 };
    float rect[4];
    if (!pixels || !g_vk.win_w || !g_vk.win_h) {
        jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_VIDEO_SUBTITLES);
        return;
    }
    if (g_vk.subtitle_cap < pixels * 4u) {
        uint8_t* grown = (uint8_t*)realloc(g_vk.subtitle_rgba, pixels * 4u);
        if (!grown) return;
        g_vk.subtitle_rgba = grown;
        g_vk.subtitle_cap = pixels * 4u;
    }
    jpt_bgra_to_rgba_premul(bgra, g_vk.subtitle_rgba, pixels);
    rect[0] = (float)x / (float)g_vk.win_w;
    rect[1] = (float)y / (float)g_vk.win_h;
    rect[2] = (float)(x + w) / (float)g_vk.win_w;
    rect[3] = (float)(y + h) / (float)g_vk.win_h;
    opts.norm_rect = rect;
    jpt_vk_renderer_submit_layer_ex(g_vk.renderer, JPT_LAYER_VIDEO_SUBTITLES, g_vk.subtitle_rgba, (uint32_t)w, (uint32_t)h, &opts);
}

/* video_hd.c's passes (the Direct3D 11 ones, on the GPU) over the whole window, as the Windows Vulkan host presents them
 * (vk_win_renderer.c vk_win_present_video_frame, video_hd.c show_frame_vulkan_gpu). */
int lx_vk_present_video(const vh_frame_t* f, const vl_layout_t* layout, const lx_vsub_image_t* subtitle) {
    static const uint8_t black[4] = { 0, 0, 0, 255 };
    jpt_vk_layer_opts_t opts = { 1, 0, 0, 0, NULL, 0 };
    jpt_vk_video_frame_t v;
    lx_replay_wait();
    int ok = 1;
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) return lx_d3d11_present_video(f, layout, subtitle);
#endif
    if (f && !layout) return 0;
    apply_gamma();
    if (!open_frame()) return 0;
    jpt_vk_renderer_set_present_options(g_vk.renderer, g_vk.cfg.vsync, g_vk.fullscreen, 1);
    jpt_vk_renderer_set_ao_params(g_vk.renderer, JPT_AO_OFF, 0.0f, 0);
    jpt_vk_renderer_clear(g_vk.renderer, 1, 0xFF000000u, 0, 0.0f, 0, 0);
    jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_FRONTEND_HD);
    jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_HOST_OVERLAYS);
    jpt_vk_renderer_clear_ui(g_vk.renderer);
    if (f) {
        const vl_stages_t stages = vl_video_stages(&f->policy, layout, f->stray_line);
        memset(&v, 0, sizeof v);
        v.rows = f->rows;
        v.stride = f->stride;
        v.palette_map = f->palette_map;
        v.palette_changed = f->palette_changed;
        v.gamma = s_gamma_set ? s_gamma : NULL;
        v.smooth = stages.smooth;
        v.deblock = stages.deblock;
        v.params.width = f->width;
        v.params.stored_rows = f->policy.stored_rows;
        v.params.shown_rows = f->policy.shown_rows;
        v.params.rebuild = f->policy.rows == VL_ROWS_REBUILD;
        v.params.parity = f->policy.parity;
        v.params.has_palette_map = f->palette_map != NULL;
        v.params.rgb565 = f->rgb565 != 0;
        v.params.video_x = layout->video.x;
        v.params.video_y = layout->video.y;
        v.params.video_w = layout->video.w;
        v.params.video_h = layout->video.h;
        v.params.out_w = (int)g_vk.win_w;
        v.params.out_h = (int)g_vk.win_h;
        v.params.side = layout->side;
        v.params.glow = stages.glow;
        v.params.progressive = f->policy.rows == VL_ROWS_PROGRESSIVE;
        v.params.stray_line = stages.stray;
        jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_VIDEO);
        ok = jpt_vk_renderer_video_draw(g_vk.renderer, &v);
    } else {
        jpt_vk_renderer_submit_layer_ex(g_vk.renderer, JPT_LAYER_VIDEO, black, 1, 1, &opts);
    }
    if (ok && subtitle) submit_subtitle(subtitle->pixels, subtitle->x, subtitle->y, subtitle->w, subtitle->h);
    else submit_subtitle(NULL, 0, 0, 0, 0);
    close_frame(0);
    return ok;
}

/* The HD loading screen over the scene, premultiplied in the view, as vk_win_renderer.c submits its frontend layer. */
static void submit_scene_frontend(const lx_scene_frame_t* frame) {
    const size_t px = (size_t)frame->frontend_w * (size_t)frame->frontend_h;
    jpt_vk_layer_opts_t opts = { 1, 2, 1, 0, NULL, 1 };
    float rect[4];
    if (!frame->frontend || frame->frontend_w <= 0 || frame->frontend_h <= 0) {
        jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_FRONTEND_HD);
        return;
    }
    if (px * 4u > g_vk.frame_rgba_cap) {
        uint8_t* grown = (uint8_t*)realloc(g_vk.frame_rgba, px * 4u);
        if (!grown) return;
        g_vk.frame_rgba = grown;
        g_vk.frame_rgba_cap = px * 4u;
    }
    jpt_bgra_to_rgba_premul(frame->frontend, g_vk.frame_rgba, px);
    view_rect(frame->width, frame->height, rect);
    opts.norm_rect = rect;
    opts.point_filter = (int)((rect[2] - rect[0]) * (float)g_vk.win_w + 0.5f) == frame->frontend_w &&
                        (int)((rect[3] - rect[1]) * (float)g_vk.win_h + 0.5f) == frame->frontend_h;
    jpt_vk_renderer_submit_layer_ex(g_vk.renderer, JPT_LAYER_FRONTEND_HD, g_vk.frame_rgba, (uint32_t)frame->frontend_w,
                                    (uint32_t)frame->frontend_h, &opts);
}

void lx_vk_present_scene(const lx_scene_frame_t* frame) {
    lx_replay_wait();
    apply_gamma();
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) {
        lx_d3d11_present_scene(frame);
        return;
    }
#endif
    if (!frame || !open_frame()) return;
    jpt_vk_renderer_set_present_options(g_vk.renderer, g_vk.cfg.vsync, g_vk.fullscreen, g_vk.cfg.stretch);
    jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_VIDEO);
    jpt_vk_renderer_clear_layer(g_vk.renderer, JPT_LAYER_VIDEO_SUBTITLES);
    submit_scene_frontend(frame);
    submit_overlay(frame->overlay, frame->overlay_w, frame->overlay_h, frame->width, frame->height);
    submit_panel(frame->width, frame->height);
    close_frame(1);
}

void lx_vk_shutdown(void) {
    lx_replay_stop();
#ifdef JPT_LX_D3D11
    if (g_vk.d3d11) lx_d3d11_shutdown();
#endif
    if (g_vk.renderer) {
        jpt_geometry_invalidate();
        jpt_vk_renderer_stats_t st;
        jpt_vk_renderer_get_stats(g_vk.renderer, &st);
        lx_log("vulkan", "pipelines: %llu created, %llu taken from the list of earlier sessions, %llu created at their "
               "first draw inside a frame (%.1f ms)", (unsigned long long)st.pipelines_created,
               (unsigned long long)st.pipelines_prewarmed, (unsigned long long)st.pipelines_first_use, st.first_use_ms);
        lx_log("vulkan", "bindless textures: %s; %llu draws through the bindless set, %llu fell back to per-batch "
               "descriptors (set full), %llu indices in use at most, %llu retired after their frames",
               jpt_vk_renderer_bindless(g_vk.renderer) ? "on" : "off", (unsigned long long)st.bindless_draws,
               (unsigned long long)st.bindless_fallback_draws, (unsigned long long)st.bindless_slots_peak,
               (unsigned long long)st.bindless_retired);
        jpt_vk_renderer_destroy(g_vk.renderer);
        g_vk.renderer = NULL;
        lx_overlay_set_gpu_panel(0);
    }
    free(g_vk.frame_rgba);
    g_vk.frame_rgba = NULL;
    g_vk.frame_rgba_cap = 0;
    free(g_vk.subtitle_rgba);
    g_vk.subtitle_rgba = NULL;
    g_vk.subtitle_cap = 0;
    g_vk.scene_begun = 0;
    if (g_vk.offscreen) g_vk.offscreen = g_vk.active = 0;
    g_vk.generation++;
}

/* ---- the operations linux_d3d_target.c draws with ---- */

static int gpu_available(void) { return g_vk.active && (g_vk.offscreen || lx_window_backend() != lx_virtual_backend()); }

/* The target keeps the guest's shape inside the launcher's render resolution. */
static void size_target(uint32_t legacy_w, uint32_t legacy_h) {
    const jpt_size_t box = render_box(g_vk.win_w, g_vk.win_h);
    unsigned w = legacy_w, h = legacy_h;
    jpt_choose_render_size((unsigned)box.width, (unsigned)box.height, (int)g_vk.win_w, (int)g_vk.win_h, legacy_w, legacy_h, &w, &h);
    jpt_vk_renderer_set_guest_size(g_vk.renderer, legacy_w, legacy_h);
    if (!w || !h || (w == g_vk.rt_w && h == g_vk.rt_h)) return;
    if (!jpt_vk_renderer_set_internal_size(g_vk.renderer, w, h)) return;
    g_vk.rt_w = w;
    g_vk.rt_h = h;
    lx_log("vulkan", "3D render target %ux%u for a %ux%u screen", w, h, legacy_w, legacy_h);
}

static int gpu_begin(uint32_t legacy_w, uint32_t legacy_h) {
    if (!g_vk.renderer) return 0;
    if (!g_vk.scene_begun) {
        size_target(legacy_w, legacy_h);
        g_vk.legacy_w = legacy_w;
        g_vk.legacy_h = legacy_h;
    }
    return open_frame();
}

static void gpu_target_size(uint32_t* w, uint32_t* h) {
    *w = g_vk.rt_w;
    *h = g_vk.rt_h;
}

static int gpu_uses_mips(void) { return g_vk.cfg.texture_filter != JPT_FILTER_ORIGINAL; }

static uint64_t gpu_texture_create(const jpt_render_tex_desc_t* desc, const void* pixels) {
    return g_vk.renderer ? jpt_vk_renderer_create_texture(g_vk.renderer, desc, pixels) : 0;
}

static int gpu_texture_update(uint64_t id, const jpt_render_tex_desc_t* desc, const void* pixels, const jpt_render_rect_t* dirty) {
    return g_vk.renderer && jpt_vk_renderer_update_texture(g_vk.renderer, id, desc, pixels, dirty);
}

static int gpu_texture_alive(uint64_t id) { return g_vk.renderer && jpt_vk_renderer_texture_alive(g_vk.renderer, id); }

static void gpu_texture_destroy(uint64_t id) {
    if (g_vk.renderer && id) jpt_vk_renderer_destroy_texture(g_vk.renderer, id);
}

static void gpu_scissor(int enabled, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    jpt_vk_renderer_set_viewport(g_vk.renderer, 0, 0, g_vk.rt_w, g_vk.rt_h);
    jpt_vk_renderer_set_scissor(g_vk.renderer, enabled, x, y, w, h);
}

static int gpu_draw(const jpt_render_state_t* state, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                    const uint16_t* indices, uint32_t index_count) {
    return jpt_vk_renderer_draw(g_vk.renderer, state, (jpt_render_prim_t)prim, vertices, count, indices, NULL, index_count) ==
           JPT_VK_DRAW_SUBMITTED;
}

static int gpu_draw_tl(const jpt_render_state_t* state, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                       const uint16_t* indices, uint32_t index_count, float scale_x, float scale_y) {
    return jpt_vk_renderer_draw_scaled(g_vk.renderer, state, (jpt_render_prim_t)prim, vertices, count, indices, index_count, scale_x,
                                       scale_y) == JPT_VK_DRAW_SUBMITTED;
}

static void gpu_clear(int color, uint32_t argb, int depth, float z) {
    jpt_vk_renderer_clear(g_vk.renderer, color, argb, depth, z, depth, 0);
}

static void gpu_select_waves(uint32_t slot) { jpt_vk_renderer_select_waves(g_vk.renderer, slot); }

static void gpu_water_params(float strength, float rhw_metre, const float b[4], const float* waves, uint32_t w, uint32_t h) {
    jpt_vk_renderer_set_water_params(g_vk.renderer, strength, rhw_metre, b[0], b[1], b[2], b[3], waves, w, h);
}

static void gpu_sky_params(const float s[5]) { jpt_vk_renderer_set_sky_params(g_vk.renderer, s[0], s[1], s[2], s[3], s[4]); }

static void gpu_ao_params(int level, float tan_half_height, int gameplay) {
    jpt_vk_renderer_set_ao_params(g_vk.renderer, level, tan_half_height, gameplay);
}

static int gpu_read_scene(const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h, uint16_t* out, size_t pitch) {
    return jpt_vk_renderer_read_scene_rgb565(g_vk.renderer, box, legacy_w, legacy_h, out, pitch);
}

static int gpu_read_last(uint16_t* out, uint32_t w, uint32_t h, size_t pitch) {
    return g_vk.renderer && jpt_vk_renderer_read_last_frame_rgb565(g_vk.renderer, out, w, h, pitch);
}

static int gpu_overlay(const uint32_t* bgra, size_t pitch, const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h, int opaque) {
    return jpt_vk_renderer_draw_overlay(g_vk.renderer, bgra, pitch, box, legacy_w, legacy_h, opaque);
}

static int gpu_overlay_depth(const uint32_t* packed, size_t pitch, const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h) {
    return jpt_vk_renderer_draw_overlay_depth(g_vk.renderer, packed, pitch, box, legacy_w, legacy_h);
}

static unsigned gpu_generation(void) { return g_vk.generation; }

/* The guest's texels, CLUTs and bump tables in the renderer's four polygon buffers (vk_win_renderer.c). */
static struct {
    const jpt_vk_renderer_t* renderer;
    unsigned generation;
    tgpu_texture_cache_t textures, bump_tables, bump_cluts;
    tgpu_clut_cache_t cluts;
    uint32_t texel_offset, clut_slot, bump_table_offset, bump_clut_offset;
    int prepared;
} s_poly;

static void poly_caches_reset(void) {
    tgpu_texture_cache_reset(&s_poly.textures, JPT_VK_POLY_TEXEL_BYTES);
    tgpu_clut_cache_reset(&s_poly.cluts);
    tgpu_texture_cache_reset(&s_poly.bump_tables, JPT_VK_POLY_TABLE_BYTES);
    tgpu_texture_cache_reset(&s_poly.bump_cluts, JPT_VK_POLY_BUMP_CLUT_BYTES);
}

static int poly_upload(jpt_vk_poly_pool_t pool, int64_t at, const void* data, uint32_t bytes, int upload) {
    if (!upload || jpt_vk_renderer_poly_upload(g_vk.renderer, pool, (uint32_t)at, data, bytes)) return 1;
    poly_caches_reset();
    return 0;
}

static gpu_polygon_status_t gpu_texture_polygon_prepare(const gpu_texture_polygon_t* p) {
    int64_t texels;
    int upload;
    s_poly.prepared = 0;
    if (!g_vk.renderer || !g_vk.scene_begun || !g_vk.legacy_w) return GPU_POLYGON_NO_TARGET;
    if (p->count < 3 || p->count > JPT_VK_POLY_MAX_VERTICES || p->origin_bytes || !jpt_vk_renderer_poly_ready(g_vk.renderer))
        return GPU_POLYGON_NO_RESOURCES;
    if (s_poly.renderer != g_vk.renderer || s_poly.generation != g_vk.generation) {
        poly_caches_reset();
        s_poly.renderer = g_vk.renderer;
        s_poly.generation = g_vk.generation;
    }
    if ((texels = tgpu_texture_cache_find(&s_poly.textures, p->texels, p->texel_bytes, g_vk.frames, &upload)) < 0 ||
        !poly_upload(JPT_VK_POLY_TEXELS, texels, p->texels, p->texel_bytes, upload))
        return GPU_POLYGON_NO_RESOURCES;
    s_poly.texel_offset = (uint32_t)texels;
    if (p->kind == GPU_POLYGON_BUMP) {
        int64_t table = tgpu_texture_cache_find_checked(&s_poly.bump_tables, p->bump_table, TGPU_BUMP_TABLE_BYTES, &upload), clut;
        if (table < 0 || !poly_upload(JPT_VK_POLY_BUMP_TABLES, table, p->bump_table, TGPU_BUMP_TABLE_BYTES, upload))
            return GPU_POLYGON_NO_RESOURCES;
        s_poly.bump_table_offset = (uint32_t)table;
        clut = tgpu_texture_cache_find_checked(&s_poly.bump_cluts, (const uint8_t*)p->clut, p->clut_entries * 2u, &upload);
        if (clut < 0 || !poly_upload(JPT_VK_POLY_BUMP_CLUT, clut, p->clut, p->clut_entries * 2u, upload))
            return GPU_POLYGON_NO_RESOURCES;
        s_poly.bump_clut_offset = (uint32_t)clut / 2u;
    } else if (p->kind != GPU_POLYGON_GOURAUD) {
        s_poly.clut_slot = tgpu_clut_cache_find(&s_poly.cluts, p->clut, &upload);
        if (!poly_upload(JPT_VK_POLY_CLUT, (int64_t)s_poly.clut_slot * TGPU_CLUT_ENTRIES * 2, p->clut, TGPU_CLUT_ENTRIES * 2u, upload))
            return GPU_POLYGON_NO_RESOURCES;
    }
    s_poly.prepared = 1;
    return GPU_POLYGON_READY;
}

/* The Gouraud CLUT rows the captured walk reaches, known once the spans ran. */
static int poly_upload_shade(const gpu_texture_polygon_t* p) {
    int upload;
    int64_t clut;
    if (!p->shades || p->shades > GPU_POLYGON_SHADES || p->clut_entries < TGPU_CLUT_ENTRIES) return 0;
    clut = tgpu_texture_cache_find(&s_poly.bump_cluts, (const uint8_t*)p->clut, p->clut_entries * 2u, g_vk.frames, &upload);
    if (clut < 0 || !poly_upload(JPT_VK_POLY_BUMP_CLUT, clut, p->clut, p->clut_entries * 2u, upload)) return 0;
    s_poly.bump_clut_offset = (uint32_t)clut / 2u;
    return 1;
}

static int gpu_texture_polygon(const gpu_texture_polygon_t* p) {
    jpt_vk_poly_constants_t c;
    const int prepared = s_poly.prepared;
    s_poly.prepared = 0;
    if (!prepared || !g_vk.renderer || !g_vk.scene_begun || p->count < 3 || p->count > JPT_VK_POLY_MAX_VERTICES || p->origin_bytes)
        return 0;
    if (p->kind == GPU_POLYGON_GOURAUD && !poly_upload_shade(p)) return 0;
    memset(&c, 0, sizeof c);
    for (unsigned i = 0; i < p->count; i++) {
        c.xy[i >> 1][(i & 1u) * 2u] = p->x[i];
        c.xy[i >> 1][(i & 1u) * 2u + 1u] = p->y[i];
        if (p->depth_test) c.depth[i >> 2][i & 3u] = p->depth[i];
    }
    memcpy(c.u, p->plane[0], 3 * sizeof(float));
    memcpy(c.v, p->plane[1], 3 * sizeof(float));
    memcpy(c.w, p->plane[2], 3 * sizeof(float));
    c.origin[0] = p->plane[3][0];
    c.origin[1] = p->plane[3][1];
    c.size[0] = (float)g_vk.legacy_w;
    c.size[1] = (float)g_vk.legacy_h;
    c.size[2] = (float)g_vk.legacy_w / (float)(g_vk.rt_w ? g_vk.rt_w : g_vk.legacy_w);
    c.size[3] = (float)g_vk.legacy_h / (float)(g_vk.rt_h ? g_vk.rt_h : g_vk.legacy_h);
    c.clamp[0] = p->umin;
    c.clamp[1] = p->umax;
    c.clamp[2] = p->vmax;
    c.clamp[3] = p->clamped ? 1.0f : 0.0f;
    c.tex[0] = s_poly.texel_offset;
    c.tex[1] = p->line;
    c.tex[2] = p->umask;
    c.tex[3] = p->tile_mask;
    c.lut[0] = s_poly.clut_slot * TGPU_CLUT_ENTRIES;
    c.bump[0] = s_poly.bump_table_offset;
    c.bump[1] = p->light_theta;
    c.bump[2] = s_poly.bump_clut_offset;
    if (p->kind == GPU_POLYGON_GOURAUD) {
        memcpy(c.shade, p->shade, (size_t)p->shades * sizeof p->shade[0]);
        c.shade_info[0] = p->shades;
        c.shade_info[1] = p->clut_entries / TGPU_CLUT_ENTRIES - 1u;
        c.shade_info[2] = s_poly.bump_clut_offset;
    }
    c.shade_info[3] = p->depth_test != 0;
    return jpt_vk_renderer_poly_draw(g_vk.renderer, (int)p->kind, &c, p->count);
}

static int gpu_memory(uint64_t* budget, uint64_t* usage) {
    return g_vk.renderer && jpt_vk_context_memory_budget(jpt_vk_renderer_context(g_vk.renderer), budget, usage);
}

static int gpu_shade_ready(void) { return g_vk.renderer && jpt_vk_renderer_shade_ready(g_vk.renderer); }

static void gpu_shade_materials(const uint32_t (*materials)[4], uint32_t count) {
    if (g_vk.renderer) jpt_vk_renderer_shade_materials(g_vk.renderer, materials, count);
}

static void gpu_shade_fog(const float* tables, const float* params, uint32_t count) {
    if (g_vk.renderer) jpt_vk_renderer_shade_fog(g_vk.renderer, tables, params, count);
}

static int gpu_terrain_mesh(const jpt_terrain_mesh_t* mesh) { return g_vk.renderer && jpt_vk_renderer_terrain_mesh(g_vk.renderer, mesh); }

static int gpu_terrain_draw(const jpt_render_state_t* state, const jpt_terrain_draw_t* draw) {
    return jpt_vk_renderer_terrain_draw(g_vk.renderer, state, draw) == JPT_VK_DRAW_SUBMITTED;
}

static int gpu_mesh_draw(const jpt_render_state_t* state, const jpt_mesh_gpu_store_t* store, const jpt_mesh_gpu_draw_t* draw) {
    return g_vk.renderer && jpt_vk_renderer_mesh_draw(g_vk.renderer, state, store, draw) == JPT_VK_DRAW_SUBMITTED;
}

_Static_assert(LX_GPU_WAVE_SLOTS == JPT_VK_WAVE_SLOTS, "one wave field per renderer slot");
_Static_assert(GPU_POLYGON_SHADES == JPT_VK_POLY_SHADES && GPU_POLYGON_GOURAUD == JPT_VK_POLY_KIND_GOURAUD &&
                   GPU_POLYGON_BUMP == JPT_VK_POLY_KIND_BUMP && GPU_POLYGON_TEXTURE == JPT_VK_POLY_KIND_TEXTURE,
               "GPU polygon kinds and shades as the renderer's");

static const lx_gpu_ops_t k_gpu_ops = {
    "Vulkan",          gpu_available,     gpu_begin,         gpu_target_size,     gpu_uses_mips, gpu_texture_create,
    gpu_texture_update, gpu_texture_alive, gpu_texture_destroy, gpu_scissor,       gpu_draw,      gpu_clear,
    gpu_select_waves,  gpu_water_params,  gpu_sky_params,    gpu_ao_params,       gpu_read_scene, gpu_read_last,
    gpu_overlay,       gpu_generation,    gpu_texture_polygon_prepare, gpu_texture_polygon, gpu_memory,
    NULL,              gpu_draw_tl,
    gpu_shade_ready,   gpu_shade_materials,
    gpu_shade_fog,     gpu_terrain_mesh,  gpu_terrain_draw,
    gpu_mesh_draw,     gpu_overlay_depth,
};


const lx_gpu_ops_t* lx_vk_offscreen_gpu(uint32_t width, uint32_t height) {
    jpt_vk_renderer_desc_t desc;
    char err[256] = { 0 };
    lx_vk_shutdown();
    jpt_config_defaults(&g_vk.cfg);
    memset(&desc, 0, sizeof desc);
    desc.log_fn = vk_log_bridge;
    desc.cfg.guest_w = 640;
    desc.cfg.guest_h = 480;
    desc.cfg.internal_w = desc.cfg.window_w = width;
    desc.cfg.internal_h = desc.cfg.window_h = height;
    desc.cfg.msaa = 1u;
    desc.cfg.texture_filter = g_vk.cfg.texture_filter;
    desc.cfg.water_refraction = lx_d3d_water_enabled();
    desc.cfg.fov_degrees = g_vk.cfg.fov;
    g_vk.renderer = jpt_vk_renderer_create(&desc, err, sizeof err);
    if (!g_vk.renderer) {
        lx_log("vulkan", "no headless renderer: %s", err);
        return NULL;
    }
    g_vk.rt_w = g_vk.win_w = width;
    g_vk.rt_h = g_vk.win_h = height;
    g_vk.d3d11 = 0;
    g_vk.active = g_vk.offscreen = 1;
    return &k_gpu_ops;
}
