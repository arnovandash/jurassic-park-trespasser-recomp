#include "linux_features.h"

#include <stdio.h>
#include <string.h>

#include "active_profile.h"
#include "cheats.h"
#include "compass_policy.h"
#include "debug_menu.h"
#include "engine_mode.h"
#include "guest_abi.h"
#include "guest_features.h"
#include "guest_kernels.h"
#include "guest_memory.h"
#include "guest_ui_model.h"
#include "guest_abi.h"
#include "guest_va.h"
#include "host_input.h"
#include "linux_gdi32.h"
#include "l10n.h"
#include "level_actions.h"
#include "linux_d3d.h"
#include "stable_terrain.h"
#include "texhw_guest.h"
#include "linux_display.h"
#include "linux_gamepad.h"
#include "linux_guest_ui.h"
#include "linux_host.h"
#include "linux_log.h"
#include "linux_mouse.h"
#include "linux_msvcrt.h"
#include "linux_overrides.h"
#include "linux_panel.h"
#include "linux_prompts.h"
#include "linux_resource.h"
#include "linux_frontend.h"
#include "linux_settings.h"
#include "linux_spine.h"
#include "linux_text.h"
#include "linux_ui_canvas.h"
#include "jpt_l10n.h"
#include "linux_user32.h"
#include "minimap.h"
#include "early_transparent.h"
#include "scene_walk.h"
#include "polygon_partition.h"
#include "geometry_kernels.h"
#include "polygon_sort.h"
#include "span_kernels.h"
#include "tutorial_prompts.h"
#include "linux_game_text.h"
#include "video_hd_platform.h"

#define RT_STRING 6u
#define STRING_BLOCK 16u
#define DATA_DIR_MAX 512

static char s_game_dir[DATA_DIR_MAX], s_settings_file[DATA_DIR_MAX];
static int s_started, s_lifted_kernels;
static recomp_func_t s_cinput_lifted;

int guest_ui_probe(guest_ui_view_t* out) { return lx_guest_ui_probe(out); }

const char* guest_ui_class_name(uint32_t vtable) { return guest_ui_model_class_name(jpt_gva_table(), vtable); }

int guest_writable(uint32_t va, uint32_t bytes) { return bytes == 0 || gm_ptr_checked(va, bytes, 1) != NULL; }

int guest_data_dir(char* out, size_t cap) { return s_game_dir[0] && snprintf(out, cap, "%s/data", s_game_dir) < (int)cap; }

int guest_load_string(unsigned id, char* out, int cap) {
    const jpt_lift_data_t* lift = jpt_active_lift_data();
    uint32_t data, size;
    const uint8_t* p;
    unsigned index = id % STRING_BLOCK;
    if (!lift || cap <= 0 || !lx_resource_find(lift->expected.image_base, RT_STRING, id / STRING_BLOCK + 1u, &data, &size)) return 0;
    p = (const uint8_t*)gm_ptr_checked(data, size, 0);
    if (!p) return 0;
    for (unsigned i = 0; i < STRING_BLOCK; i++) {
        uint32_t length;
        if (size < 2) return 0;
        length = (uint32_t)p[0] | (uint32_t)p[1] << 8;
        if (size < 2 + 2 * length) return 0;
        if (i == index) {
            int n = 0;
            for (uint32_t k = 0; k < length && n < cap - 1; k++) {
                uint32_t unit = (uint32_t)p[2 + 2 * k] | (uint32_t)p[3 + 2 * k] << 8;
                out[n++] = unit < 0x100u ? (char)unit : '?';
            }
            out[n] = 0;
            return length > 0;
        }
        p += 2 + 2 * length;
        size -= 2 + 2 * length;
    }
    return 0;
}

int host_key_held(unsigned vk) { return lx_user32_key_held(vk); }

void host_delete_gdi_object(uint32_t handle) { lx_gdi_delete_object(handle); }

uint32_t host_pad_buttons(void) {
#ifdef JPT_LINUX_SDL_VIDEO
    const pad_state_t* s = lx_gamepad_state();
    return s ? s->buttons : 0;
#else
    return 0;
#endif
}

int host_input_focused(void) {
    lx_mouse_snapshot_t m;
    lx_mouse_snapshot(&m);
    return m.focused;
}

int host_panel_visible(void) { return debug_menu_visible(); }

void host_post_key(unsigned vk) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = LX_EV_KEY, ev.vk = vk, ev.down = 1, ev.synthetic = 1;
    lx_user32_inject_event(&ev);
    ev.down = 0;
    lx_user32_inject_event(&ev);
}

void host_overlay_changed(void) { lx_gamepad_overlay_changed(); }

static void panel_input_changed(void) {
    lx_mouse_update();
    lx_gamepad_overlay_changed();
}

void host_post_key_up(unsigned vk) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = LX_EV_KEY, ev.vk = vk, ev.down = 0, ev.synthetic = 1;
    lx_user32_inject_event(&ev);
}

void host_post_char(char c) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = LX_EV_CHAR, ev.vk = (uint32_t)(unsigned char)c, ev.synthetic = 1;
    lx_user32_inject_event(&ev);
}

void host_pad_cursor_set(int x, int y) { lx_user32_cursor_set(x, y); }

int host_game_cursor(int* x, int* y) {
    long lx, ly;
    if (!lx_user32_cursor_get(&lx, &ly)) return 0;
    *x = (int)lx, *y = (int)ly;
    return 1;
}

void host_post_mouse(int kind) {
    static const uint32_t messages[] = { 0x0201u, 0x0202u, 0x0203u, 0x0200u };
    long x = 0, y = 0;
    uint32_t window = lx_user32_main_window();
    if (kind < 0 || kind > HOST_MOUSE_MOVE || !window || !lx_user32_cursor_get(&x, &y)) return;
    lx_user32_post(window, messages[kind], kind == HOST_MOUSE_UP ? 0u : 1u, ((uint32_t)(y & 0xFFFF) << 16) | (uint32_t)(x & 0xFFFF));
}

static int loc_text_active(void) { return g_cur_func == GVA(0x0040C780); }

void lx_features_lifted_kernels(int on) { s_lifted_kernels = on; }

static recomp_func_t lifted_entry(uint32_t va) { return lx_find_entry(va); }

static void install_span_kernels(void) {
    static const char* const names[SPAN_KINDS] = { "CLUT", "transparent", "Gouraud transparent", "Gouraud", "bump" };
    const unsigned on = span_kernels_install(jpt_active_lift(), lifted_entry);
    char list[96] = "";
    for (int k = 0; k < SPAN_KINDS; k++)
        if (on & (1u << k)) snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", list[0] ? ", " : "", names[k]);
    host_log("renderer", "SelfMod span walkers: native %s (JPT_SPAN_KERNELS=0 keeps the lifted ones)", on ? list : "none");
}

static void span_kernels_summary(void) {
    static const char* const names[SPAN_KINDS] = { "CLUT", "transparent", "Gouraud transparent", "Gouraud", "bump" };
    span_kernel_stats_t st;
    span_kernels_stats(&st);
    for (int k = 0; k < SPAN_KINDS; k++) {
        const uint64_t* c = st.calls[k];
        const uint64_t total = c[SPAN_NATIVE] + c[SPAN_FALLBACK_GUARD] + c[SPAN_FALLBACK_YIELD] + c[SPAN_FALLBACK_ALIAS] +
                               c[SPAN_FALLBACK_SIZE];
        if (!total) continue;
        host_log("renderer", "span walker %s: %llu calls, %llu native (%llu px), lifted: %llu first call, %llu yield, "
                 "%llu overlap, %llu size", names[k], (unsigned long long)total, (unsigned long long)c[SPAN_NATIVE],
                 (unsigned long long)st.pixels[k], (unsigned long long)c[SPAN_FALLBACK_GUARD],
                 (unsigned long long)c[SPAN_FALLBACK_YIELD], (unsigned long long)c[SPAN_FALLBACK_ALIAS],
                 (unsigned long long)c[SPAN_FALLBACK_SIZE]);
    }
}

static void partition_summary(void) {
    polygon_partition_stats_t st;
    unsigned long long fallbacks = 0;
    polygon_partition_stats(&st);
    for (int i = 0; i < POLYGON_PARTITION_FALLBACKS; i++) fallbacks += st.fallbacks[i];
    if (!st.calls) return;
    host_log("renderer",
             "polygon occlusion pass (sub_0055DD20): %llu calls, %llu native (%llu of them depth-sorted), lifted %llu: %llu alias, "
             "%llu capacity, %llu layout, %llu yield, %llu vertex overlap | native per call: %.0f polygons (largest %llu), %.1f "
             "candidates, %.0f occluders, %.0f occluder tests, %.1f hits",
             st.calls, st.native, st.sorted_calls, fallbacks, st.fallbacks[POLYGON_PARTITION_FALLBACK_ALIAS],
             st.fallbacks[POLYGON_PARTITION_FALLBACK_CAPACITY], st.fallbacks[POLYGON_PARTITION_FALLBACK_LAYOUT],
             st.fallbacks[POLYGON_PARTITION_FALLBACK_YIELD], st.fallbacks[POLYGON_PARTITION_FALLBACK_AREA],
             st.native ? (double)st.polygons / (double)st.native : 0.0, st.largest,
             st.native ? (double)st.candidates / (double)st.native : 0.0, st.native ? (double)st.occluders / (double)st.native : 0.0,
             st.native ? (double)st.compares / (double)st.native : 0.0, st.native ? (double)st.hits / (double)st.native : 0.0);
}

static void early_transparent_summary(void) {
    early_transparent_stats_t st;
    early_transparent_stats(&st);
    if (!st.calls) return;
    host_log("renderer",
             "transparent polygons before the depth sort: %llu frames, %.0f polygons per frame (largest %llu), "
             "%.1f regular transparent drawn early and %.1f refused by the game's draw (left to the sort), %.3f ms per frame",
             st.calls, (double)st.polygons / (double)st.calls, st.largest, (double)st.drawn / (double)st.calls,
             (double)st.refused / (double)st.calls, st.ms / (double)st.calls);
}

static void geometry_summary(void) {
    geometry_stats_t st;
    geometry_kernels_stats(&st);
    if (!st.calls) return;
    host_log("renderer", "mesh point transform (sub_0048F760): %llu calls, %llu native (%.0f points each), %llu lifted",
             st.calls, st.native, st.native ? (double)st.points / (double)st.native : 0.0, st.lifted);
}

static void walk_summary(void) {
    scene_walk_stats_t st;
    scene_walk_stats(&st);
    if (!st.calls) return;
    host_log("renderer",
             "walk over the scene's partitions (sub_00519B20): %llu calls, %llu left to the lifted body | native: %llu hidden, "
             "%llu out of range, %llu empty, %llu out of sight, %llu accepted",
             st.calls, st.retail, st.hidden, st.out_of_range, st.empty, st.out_of_sight, st.accepted);
}

static void sort_summary(void) {
    polygon_sort_stats_t st;
    polygon_sort_stats(&st);
    if (!st.quick && !st.insertion && !st.unguarded) return;
    host_log("renderer",
             "polygon sort (sub_0052B250/0052B340/0052B3B0): %llu quicksorts, %llu on host arrays (%.0f pointers each), %llu "
             "insertion and %llu unguarded insertion sorts, %llu handed to the lifted bodies",
             st.quick, st.host, st.host ? (double)st.pointers / (double)st.host : 0.0, st.insertion, st.unguarded, st.lifted);
}

static const lx_lift_call_t (*s_lift_calls)[JPT_GSUB_COUNT];

void lx_features_lift_calls(const lx_lift_call_t (*by_lift)[JPT_GSUB_COUNT]) { s_lift_calls = by_lift; }

static int bind_lift_calls(void) {
    const lx_lift_call_t* row;
    if (!s_lift_calls || jpt_active_lift() == JPT_LIFT_NONE) return 0;
    row = s_lift_calls[jpt_active_lift()];
    for (int i = 0; i < JPT_GSUB_COUNT; i++)
        if (!row[i]) return 0;
    memcpy(jpt_gsub, row, sizeof jpt_gsub);
    return 1;
}

int lx_features_start(const jpt_config_t* cfg, const char* game_dir, const char* version, const char* settings_file, const char* cache_dir) {
    char error[256];
    const jpt_game_version_t* v = jpt_game_version_by_id(version ? version : "en-116");
    snprintf(s_game_dir, sizeof s_game_dir, "%s", game_dir ? game_dir : "");
    snprintf(s_settings_file, sizeof s_settings_file, "%s", settings_file ? settings_file : "");
    if (!v || !jpt_profile_activate(v, error, sizeof error)) {
        lx_log("host", "no profile for %s: %s", version ? version : "en-116", v ? error : "unknown version");
        return 0;
    }
    if (!bind_lift_calls() && !s_lifted_kernels) {
        lx_log("host", "%s: the host kernels have no lifted functions to call (GSUB table not bound)", v->id);
        jpt_profile_reset();
        return 0;
    }
    if (!guest_overrides_enable()) {
        jpt_profile_reset();
        return 0;
    }
    {
        jpt_config_t language = *cfg;
        jpt_config_select_language(&language, v);
        l10n_init(cache_dir ? cache_dir : "cache", "C:", game_dir, language.language, v);
        l10n_set_user_folder("D:\\");
        lx_text_set_codepage(jpt_l10n_display_codepage());
    }
    engine_world_detail_set_gpu_meshes(lx_d3d_draws_meshes() && !engine_limits_original());
    guest_features_configure(cfg);
    cheats_start(cfg->cheat);
    minimap_configure(cfg->minimap);
    cp_configure(cfg->compass, cfg->waypoints);
    guest_features_install();
    {
        const int wide = widescreen_install_modes() && widescreen_install_camera(cfg->aspect);
        lx_display_configure(cfg, wide);
        terrain_quality_set_render_height(lx_display_hardware_mode().height);
    }
    terrain_quality_install();
    stable_terrain_install(lx_d3d_hardware() ? lx_d3d_draw_terrain : NULL, texhw_terrain_lights);
    stable_terrain_install_lists(GSUB(0x0049CE90));
    stable_terrain_set_scene_target(lx_d3d_scene_surface);
    lx_d3d_set_draw_skip(stable_terrain_skip_draw);
    engine_limits_install(lx_d3d_hardware(), cfg->texture_filter != JPT_FILTER_ORIGINAL);
    engine_heaps_install();
    if (!s_lifted_kernels) {
        guest_kernels_install();
        install_span_kernels();
        if (!hle_msvcrt_install_ftol(FTOL_THUNK_VA)) host_log("host", "the _ftol import thunk keeps its lifted dispatch");
    }
    lx_d3d_guest_install(cfg);
    video_hd_install();
    menu_audio_install();
    l10n_install();
    lx_game_text_install();
    lx_prompts_install();
    lx_frontend_install();
    lx_ui_canvas_install();
    debug_menu_set_hooks(panel_input_changed, lx_panel_hits);
    lx_features_install_cinput();
    lx_gdi_set_text_boost(loc_text_active);
    lx_gdi_set_text_layer(lx_game_text_drawing);
    engine_limits_log(lx_d3d_hardware(), engine_filter_label(cfg->texture_filter), cfg->msaa, cfg->vsync);
    s_started = 1;
    return 1;
}

void lx_features_stop(void) {
    if (!s_started) return;
    s_started = 0;
    engine_limits_cache_summary();
    span_kernels_summary();
    partition_summary();
    early_transparent_summary();
    sort_summary();
    geometry_summary();
    walk_summary();
    span_kernels_uninstall();
    guest_features_stop();
    lx_d3d_guest_remove();
    lx_panel_release();
    lx_ui_canvas_remove();
    lx_frontend_reset();
    lx_prompts_reset();
    jpt_l10n_set_display_codepage(0);
    lx_text_set_codepage(1252);
    lx_overrides_reset();
    lx_display_reset();
    lx_host_reset();
    jpt_profile_reset();
}

int lx_features_running(void) { return s_started; }

#define SINPUT_IN_CINPUT 0x08u
#define SINPUT_ROTATE_X 0x04u
#define SINPUT_MOVE_X 0x0Cu
#define SINPUT_MOVE_Y 0x10u
#define SINPUT_STATE 0x14u
#define SINPUT_HIT 0x18u

/* The read's result only (look, move, held commands, new presses): what CInput itself keeps is left alone. */
static void clear_result(uint32_t sinput) {
    const float zero = 0.0f;
    uint32_t bits;
    memcpy(&bits, &zero, sizeof bits);
    MEM32(sinput + SINPUT_ROTATE_X) = bits;
    MEM32(sinput + SINPUT_ROTATE_X + 4) = bits;
    MEM32(sinput + SINPUT_MOVE_X) = bits;
    MEM32(sinput + SINPUT_MOVE_Y) = bits;
    MEM32(sinput + SINPUT_STATE) = 0;
    MEM32(sinput + SINPUT_HIT) = 0;
}

/* CInput::tinReadDefaultControls(this): the gamepad's own hook runs around the original, then a menu of the host empties the result
 * and the cheats that take the input (the free camera) do. */
static void cinput_read(void) {
    uint32_t self = g_ecx, result;
    if (g_alias_entry) {
        s_cinput_lifted();
        return;
    }
    lx_gamepad_read_around(self, s_cinput_lifted);
    result = g_eax; /* the caller copies the SInput from it (sub_005F7EA0) */
    level_actions_input(self + SINPUT_IN_CINPUT);
    if (!overlay_blocks_gameplay()) script_engine_input(self + SINPUT_IN_CINPUT);
    if (overlay_blocks_gameplay() || cheats_take_input(self + SINPUT_IN_CINPUT)) clear_result(self + SINPUT_IN_CINPUT);
    g_eax = result;
}

int lx_features_install_cinput(void) { return guest_override_install(GVA(0x005F80B0), cinput_read, &s_cinput_lifted); }

int lx_features_pointer_move(int x, int y) { return s_started && debug_menu_visible() && debug_menu_pointer(0, x, y); }

int lx_features_pointer_button(unsigned button, int down, int x, int y) {
    if (!s_started || !debug_menu_visible()) return 0;
    if (button == 1 && down) debug_menu_pointer(1, x, y);
    return 1;
}

void lx_features_display_mode_changed(int fullscreen) {
    if (s_started && s_settings_file[0]) lx_settings_save_display_mode(s_settings_file, fullscreen);
}

void lx_features_toggle_minimap(const char* source) {
    if (s_started) overlay_toggle_minimap(source, s_settings_file[0] ? s_settings_file : NULL);
}

void lx_host_ui_loop(void) {
    if (!s_started) return;
    lx_frontend_ui_frame();
    lx_gamepad_ui_loop();
    overlay_ui_loop();
    debug_menu_ui_loop();
    guest_features_step();
}
