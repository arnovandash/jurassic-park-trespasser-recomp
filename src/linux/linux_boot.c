#include "linux_boot.h"

#include "debug_menu.h"
#include "frame_metrics.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest_memory.h"
#include "host_os.h"
#include "guest_ptr.h"
#include "active_profile.h"
#include "jpt_fs.h"
#include "jpt_exit_policy.h"
#include "jpt_game_version.h"
#include "jpt_hash.h"
#include "jpt_level_scripts.h"
#include "jpt_level_world.h"
#include "jpt_lift_meta.h"
#include "jpt_renderer.h"
#include "jpt_vpath.h"
#include "guest_features.h"
#include "level_actions.h"
#include "minimap_terrain.h"
#include "stable_terrain.h"
#include "jpt_level_session.h"
#include "linux_advapi32.h"
#include "linux_dsound.h"
#include "linux_ddraw.h"
#include "linux_msvcrt.h"
#include "dsound_compat.h"
#include "smacker_compat.h"
#include "linux_gamepad.h"
#include "linux_guest_profile.h"
#include "linux_memory.h"
#include "linux_guest_quit.h"
#include "linux_shutdown.h"
#include "linux_hle.h"
#include "jpt_user_data.h"
#include "level_session.h"
#include "linux_features.h"
#include "linux_lift.h"
#include "linux_overrides.h"
#include "linux_log.h"
#include "linux_modules.h"
#include "linux_mouse.h"
#include "linux_replay.h"
#include "linux_quick.h"
#include "linux_screen.h"
#include "linux_settings.h"
#include "linux_smack.h"
#include "linux_video_subtitles.h"
#include "linux_spine.h"
#include "linux_telemetry.h"
#include "linux_user32.h"
#include "linux_vulkan.h"
#include "vertex_shade.h"

#define GUEST_STACK_BYTES (2u * 1024u * 1024u)

typedef struct {
    uint32_t entry;
} entry_call_t;

/* A world file the game is about to read: its terrain for the minimap, its scripted actions. */
static void world_loaded(const char* path, const jpt_groff_t* world, const uint8_t* bytes, size_t size) {
    minimap_terrain_world_loaded(path, world, bytes, size);
    stable_terrain_world_loaded(path, world);
    level_actions_world_loaded(world);
}

static void level_ready(const char* scene, unsigned generation, int ok) {
    minimap_terrain_level_ready(scene, generation, ok);
    ce_particles_level_ready(ok);
}

static void log_frame_line(const char* line) { lx_log("perf", "%s", line); }

static void prepare_saves(jpt_vpath_t* vp, const lx_boot_options_t* o, const jpt_game_version_t* version) {
    char default_saves[JPT_PATH_MAX], saves[JPT_PATH_MAX], store[JPT_PATH_MAX];
    const char* user_root = o->user_root ? o->user_root : "user_data";
    if (o->saves_dir) {
        snprintf(saves, sizeof saves, "%s", o->saves_dir);
    } else {
        snprintf(default_saves, sizeof default_saves, "%s/saves", user_root);
        if (!jpt_game_version_saves_dir(user_root, default_saves, version, saves, sizeof saves))
            snprintf(saves, sizeof saves, "%s", default_saves);
    }
    jpt_make_dirs(saves);
    snprintf(store, sizeof store, "%s", saves);
    if (jpt_custom_level_active() && jpt_custom_level_saves_dir(store, jpt_custom_level_package(), saves, sizeof saves))
        jpt_make_dirs(saves);
    jpt_vpath_mount(vp, 'D', saves);
    hle_advapi32_init(store, "C:\\", "D:\\");
}

static jpt_vpath_t* s_game_paths;

static int game_file(const char* relative, char* out, size_t cap) {
    static const char* const k_roots[] = { "C:\\", "C:\\data\\" };
    char guest[JPT_PATH_MAX];
    for (size_t i = 0; s_game_paths && i < sizeof k_roots / sizeof k_roots[0]; i++) {
        int n = snprintf(guest, sizeof guest, "%s%s", k_roots[i], relative);
        if (n > 0 && n < (int)sizeof guest && jpt_vpath_resolve(s_game_paths, guest, 0, out, cap) == JPT_VP_OK && !jpt_fs_is_dir(out)) return 1;
    }
    return 0;
}

/* The chosen package answers for C:\data and plays with its own Installed Directory (its saves name its files, and level
 * swap files are told apart only by name); the registry store stays the version's. */
static int start_custom_level(jpt_vpath_t* vp, const lx_boot_options_t* o, char* error, size_t cap) {
    const char* user_root = o->user_root ? o->user_root : "user_data";
    jpt_custom_level_deactivate();
    s_game_paths = vp;
    jpt_custom_level_set_game(game_file);
    if (!o->custom_level || !o->custom_level->scene[0]) return 1;
    if (!jpt_custom_level_activate(user_root, o->custom_level, error, cap)) return 0;
    lx_log("custom-level", "compatibility=%s", jpt_custom_level_compat_name());
    if (!jpt_custom_level_admit_start(error, cap)) return lx_log("custom-level", "%s", error), 0;
    if (error[0]) lx_log("custom-level", "%s", error);
    jpt_vpath_set_overlay(vp, 'C', "data", jpt_custom_level_find);
    s_game_paths = vp;
    jpt_custom_level_set_game(game_file);
    jpt_vpath_set_drive_overlay(vp, jpt_custom_level_find_in_game, jpt_custom_level_find_relative);
    lx_log("custom-level", "%s, scene %s loaded as %s", o->custom_level->package, o->custom_level->scene, jpt_custom_level_scene());
    for (int c = 0; c < JPT_LEVEL_CAPS; c++)
        if (jpt_custom_level_requires((jpt_level_cap_t)c)) lx_log("custom-level", "the package needs %s: on for this session only", jpt_custom_level_cap_name((jpt_level_cap_t)c));
    return 1;
}

static const char* resolve_game_dir(const char* game_dir, const jpt_game_version_t* version, char* out, size_t cap) {
    if (game_dir && version && jpt_game_version_installed(game_dir, version, out, cap)) return out;
    return game_dir;
}

#define THREAD_JOIN_MS 3000u

static void run_entry(void* arg) {
    lx_shutdown_mark_guest_main();
    if (!lx_modules_attach_imported()) lx_abort(LX_FATAL_ABI, 0, "DllMain(DLL_PROCESS_ATTACH) failed");
    lx_call_guest(((entry_call_t*)arg)->entry, LX_CDECL, 0, NULL, 0, NULL);
}

int lx_boot_process_exit_code(const lx_boot_result_t* r) {
    if (r->quit_reason != LX_QUIT_NONE) return lx_shutdown_exit_code();
    return r->crt_exit ? jpt_exit_code_for_guest_exit((int)r->exit_code, r->crt_exit_from_entry) : (int)r->exit_code;
}

const char* lx_boot_status_name(lx_boot_status_t status) {
    switch (status) {
    case LX_BOOT_SETUP_FAILED: return "BOOTSTRAP_SETUP_FAILED";
    case LX_BOOT_DATA_UNAVAILABLE: return "BOOTSTRAP_DATA_UNAVAILABLE";
    case LX_BOOT_EXITED: return "BOOTSTRAP_EXITED";
    case LX_BOOT_MISSING_IMPORT: return "BOOTSTRAP_MISSING_IMPORT";
    case LX_BOOT_REACHED_USER32: return "BOOTSTRAP_REACHED_USER32";
    case LX_BOOT_FATAL_ABI: return "BOOTSTRAP_FATAL_ABI";
    case LX_BOOT_BAD_DISPATCH: return "BOOTSTRAP_BAD_DISPATCH";
    case LX_BOOT_NOT_LIFTED: return "BOOTSTRAP_NOT_LIFTED";
    case LX_BOOT_FRAME_PRESENTED: return "BOOTSTRAP_FRAME_PRESENTED";
    case LX_BOOT_IDLE: return "BOOTSTRAP_IDLE";
    }
    return "BOOTSTRAP_UNKNOWN";
}

static lx_boot_status_t finish(lx_boot_result_t* r, lx_boot_status_t status, const char* detail) {
    r->status = status;
    jpt_level_scripts_end();
    stable_terrain_shutdown();
    jpt_session_end();
    if (status == LX_BOOT_SETUP_FAILED || status == LX_BOOT_DATA_UNAVAILABLE) jpt_custom_level_deactivate();
    if (detail) snprintf(r->detail, sizeof r->detail, "%.*s", (int)sizeof r->detail - 1, detail);
    return status;
}

static int draw_batching_off(void) {
    const char* v = getenv("JPT_DRAW_BATCH");
    return v && v[0] == '0';
}

/* Polygon colours and fog computed by the vertex shaders (vertex_shade.h); JPT_GPU_SHADE=0 compares with the processor's. */
static int gpu_shading_requested(void) {
    const char* v = getenv("JPT_GPU_SHADE");
    return !(v && v[0] == '0');
}

static void on_exit_request(uint32_t code) {
    if (code == HLE_EXIT_MISSING) {
        const char* name = ht_name(lx_current_import_va());
        lx_abort(LX_MISSING_IMPORT, lx_current_import_va(), name ? name : "?");
    }
    lx_abort(LX_EXIT, code, "ExitProcess");
}

static int read_file(const char* path, uint8_t** data, size_t* size) {
    FILE* f = fopen(path, "rb");
    long n;
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }
    *data = (uint8_t*)malloc((size_t)n);
    if (!*data || fread(*data, 1, (size_t)n, f) != (size_t)n) {
        free(*data);
        fclose(f);
        return 0;
    }
    fclose(f);
    *size = (size_t)n;
    return 1;
}

static int find_image(jpt_vpath_t* vp, const char* version, char* host, size_t cap) {
    char guest[JPT_PATH_MAX];
    snprintf(guest, sizeof guest, "C:\\versions\\%s\\guest.img", version);
    return jpt_vpath_resolve(vp, guest, 0, host, cap) == JPT_VP_OK ||
           jpt_vpath_resolve(vp, "C:\\guest.img", 0, host, cap) == JPT_VP_OK ||
           jpt_vpath_resolve(vp, "C:\\trespass.exe", 0, host, cap) == JPT_VP_OK;
}

typedef struct {
    unsigned total, implemented, from_modules;
} bind_count_t;

static uint32_t bind_import(const char* dll, const char* name, uint16_t ordinal, void* user) {
    bind_count_t* c = (bind_count_t*)user;
    uint32_t va = 0;
    c->total++;
    /* hle_resolve's order: a lifted DLL's export (msvcirt.dll) before the host's own implementation. */
    if (lx_module_resolve(dll, name, ordinal, &va) && va) c->from_modules++, c->implemented++;
    else if (hle_find_import(dll, name, ordinal)) c->implemented++;
    return hle_resolve(dll, name, ordinal, NULL);
}

static lx_boot_status_t classify(const lx_diag_t* d, lx_boot_result_t* r) {
    r->guest_eip = lx_guest_eip();
    r->caller = d->caller;
    switch (d->status) {
    case LX_EXIT:
        r->exit_code = d->va;
        return finish(r, LX_BOOT_EXITED, d->what);
    case LX_MISSING_IMPORT:
        r->guest_eip = d->caller;
        return finish(r, !strncmp(d->what, "user32.dll!", 11) ? LX_BOOT_REACHED_USER32 : LX_BOOT_MISSING_IMPORT, d->what);
    case LX_STOP:
        return finish(r, !strncmp(d->what, "frame", 5) ? LX_BOOT_FRAME_PRESENTED : LX_BOOT_IDLE, d->what);
    case LX_BAD_DISPATCH: return finish(r, LX_BOOT_BAD_DISPATCH, d->what);
    case LX_NOT_LIFTED: return finish(r, LX_BOOT_NOT_LIFTED, d->what);
    default: return finish(r, LX_BOOT_FATAL_ABI, d->what);
    }
}

void lx_boot_options_init(lx_boot_options_t* o, const char* game_dir, const char* version, const char* user_root, const char* saves_dir,
                          lx_window_backend_t* backend, int unbounded) {
    memset(o, 0, sizeof *o);
    o->game_dir = game_dir, o->version = version, o->user_root = user_root, o->saves_dir = saves_dir;
    o->backend = backend, o->unbounded = unbounded;
}

lx_boot_status_t lx_boot_headless(const lx_boot_options_t* o, lx_boot_result_t* r) {
    const jpt_game_version_t* version = jpt_game_version_by_id(o->version ? o->version : "en-116");
    const lx_lift_t* image = version ? lx_lift_for_version(version) : NULL;
    char version_dir[JPT_PATH_MAX], host_image[JPT_PATH_MAX], hash[65], err[128], custom_error[512];
    const char* mount_dir;
    uint8_t* bytes = NULL;
    size_t size = 0;
    jpt_vpath_t* vp = jpt_vpath_new();
    gm_image_t img;
    bind_count_t counts = { 0, 0, 0 };
    lx_thread_t* thread;
    entry_call_t call;
    lx_status_t run_status;
    lx_boot_status_t status;
    int threads_ended;
    const uint32_t* reached;
    const lx_module_def_t* module_defs;
    size_t module_count;
    jpt_config_t settings;

    memset(r, 0, sizeof *r);
    if (!image) {
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, version ? "this program does not carry the version's lift" : "unknown game version");
    }
    if (jpt_lift_meta_check(&jpt_lift_data[image->lift].expected, image->meta) != JPT_LIFT_META_OK) {
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "the linked lift is not the one this program was built to carry");
    }
    mount_dir = resolve_game_dir(o->game_dir, version, version_dir, sizeof version_dir);
    if (!vp || !mount_dir || !jpt_vpath_mount(vp, 'C', mount_dir)) {
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "cannot map the game folder");
    }
    if (!start_custom_level(vp, o, custom_error, sizeof custom_error)) {
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, custom_error);
    }
    if (!find_image(vp, o->version ? o->version : "en-116", host_image, sizeof host_image)) {
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_DATA_UNAVAILABLE, "no guest image in the game folder");
    }
    if (!read_file(host_image, &bytes, &size)) {
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "cannot read the guest image");
    }
    jpt_sha256_buffer_hex(bytes, size, hash);
    if (strcmp(hash, image->meta->source_sha256) != 0) {
        free(bytes);
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "the guest image is not the build the lift was generated from");
    }
    if (!gm_init(0, 0) || !ht_init() ||
        gm_pe_map_memory(bytes, size, GM_PE_PREFERRED, 0, &img, err, sizeof err) != 0) {
        free(bytes);
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "cannot lay the guest image out in its window");
    }
    free(bytes);
    r->entry = img.entry;
    r->selfmod_entries = (unsigned)image->selfmod.count;
    r->lift_hooks = lx_lift_hook_count(image->lift);
    r->overrides_listed = lx_lift_override_count(image->lift);
    if (img.base != image->meta->image_base || img.entry != image->meta->entry_va) {
        gm_shutdown();
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "the guest image does not sit where the lift expects");
    }

    lx_modules_reset();
    module_defs = image->modules;
    module_count = image->module_count;
    if (!lx_modules_map(module_defs, module_count, vp, o->version ? o->version : "en-116", err, sizeof err)) {
        gm_shutdown();
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, err);
    }
    lx_dsound_set_headless(o->backend == NULL);
    lx_smack_set_play_videos(o->play_videos);
    lx_vsub_init(o->settings_file, o->version ? o->version : "en-116");
    hle_init(vp, img.base, "C:\\trespass.exe");
    char cache_dir[JPT_PATH_MAX];
    snprintf(cache_dir, sizeof cache_dir, "%s/cache", o->user_root ? o->user_root : "user_data");
    lx_settings_set_cache_dir(cache_dir);
    lx_settings_load(o->settings_file, &settings);
    if (o->gpu) lx_d3d_set_gpu(o->gpu);
    lx_d3d_set_draw_batching(!draw_batching_off());
    vertex_shade_enable(gpu_shading_requested());
    lx_log("renderer", "polygon colours and fog in the vertex shader %s (JPT_GPU_SHADE), draw replay thread "
           "%s (JPT_REPLAY_THREAD)", vertex_shade_enabled() ? "requested" : "off", lx_replay_requested() ? "requested" : "off");
    lx_log("renderer", "early DrawPrimitive batching: %s", lx_d3d_draw_batching_state());
    if (jpt_custom_level_active()) settings.skip_intro = 1;
    hle_set_exit_handler(on_exit_request);
    prepare_saves(vp, o, version);
    lx_window_set_backend(o->backend);
    lx_virtual_reset();
    lx_screen_set_frame_hook(o->frame_hook, o->hook_user);
    lx_screen_set_frame_limit(o->unbounded ? 0 : o->frame_limit ? o->frame_limit : 1);
    lx_user32_set_idle_limit(o->unbounded ? 0 : o->idle_limit ? o->idle_limit : 200000);
    lx_spine_init(image->main, image->selfmod);
    minimap_terrain_set_cache_dir(cache_dir);
    jpt_level_world_set_loaded(world_loaded);
    jpt_session_set_level_ready(level_ready);
    if (o->use_features) lx_lift_register_overrides(image->lift);
    lx_features_lifted_kernels(o->lifted_kernels);
    lx_features_lift_calls(jpt_gsub_by_lift);
    if (o->use_features && !lx_features_start(&settings, mount_dir, o->version, o->settings_file, cache_dir)) {
        gm_shutdown();
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "the host features cannot be installed over the lifted game");
    }
#ifdef JPT_LINUX_SDL_VIDEO
    if (o->use_gamepad) {
        jpt_gamepad_settings_t pad_settings = settings.gamepad;
        lx_gamepad_init(&pad_settings);
    }
#endif
    if (o->use_features) {
        override_counts_t counts_now;
        if (!guest_overrides_check()) {
            lx_features_stop();
            gm_shutdown();
            jpt_vpath_free(vp);
            return finish(r, LX_BOOT_SETUP_FAILED, "a required override of the lifted game is missing");
        }
        counts_now = lx_overrides_counts();
        r->overrides_installed = counts_now.installed;
        r->overrides_required = counts_now.required_installed;
        lx_user32_set_ui_loop(lx_host_ui_loop);
    }
    if (!lx_modules_bind(&r->module_imports, &r->module_imports_implemented))
        return finish(r, LX_BOOT_SETUP_FAILED, "a guest module's imports cannot be bound");
    gm_pe_bind(&img, bind_import, &counts, NULL);
    r->imports_total = counts.total;
    r->imports_implemented = counts.implemented;
    r->imports_from_modules = counts.from_modules;
    {
        char renderer[64];
        level_session_start(o->version ? o->version : "en-116", jpt_renderer_session_label(lx_vk_decision(), renderer, sizeof renderer),
                            settings.language);
    }
    lx_log("boot", "%s host, %d-bit process; profile %s, %s; lifted guest code compiled for the host (no native x86 code, no emulator); "
           "guest window %p, %llu MB reserved",
           HOS_PLATFORM, (int)(sizeof(void*) * 8), o->version ? o->version : "en-116", image->meta->lift_id, (void*)gm_base(),
           (unsigned long long)(GM_SPAN >> 20));
    lx_log("Linux guest", "entry %08X, SelfMod lifted entries %u", r->entry, r->selfmod_entries);
    if (o->use_features)
        lx_log("Linux features", "%u/%u overrides installed (%u required), %u lift hooks active", r->overrides_installed,
               r->overrides_listed, r->overrides_required, r->lift_hooks);
    else
        lx_log("Linux features", "host features off: the lifted game runs as retail (%u overrides listed, %u lift hooks)", r->overrides_listed, r->lift_hooks);
    lx_log("Linux HLE", "resolved %u/%u (%u in the host, %u through the lifted DLLs)", r->imports_implemented, r->imports_total,
           r->imports_implemented - r->imports_from_modules, r->imports_from_modules);

    thread = lx_thread_new(GUEST_STACK_BYTES);
    if (!thread) {
        gm_shutdown();
        jpt_vpath_free(vp);
        return finish(r, LX_BOOT_SETUP_FAILED, "cannot allocate the guest stack");
    }
    lx_shutdown_new_run();
    lx_guest_quit_reset();
    lx_thread_attach(thread);
    call.entry = r->entry;
    lx_profile_start();
    lx_memory_reset();
    lx_telemetry_reset();
    run_status = lx_run(run_entry, &call);
    lx_profile_stop();
    status = run_status == LX_OK ? finish(r, LX_BOOT_EXITED, "the entry point returned") : classify(lx_diag(), r);
    if (status == LX_BOOT_EXITED) {
        uint32_t caller = 0;
        r->crt_exit = hle_msvcrt_exit_caller(&caller);
        r->crt_exit_from_entry = r->crt_exit && caller == r->entry;
        if (r->crt_exit_from_entry)
            lx_log("exit", "WinMain returned %u through the CRT's exit(): %s", r->exit_code,
                   r->exit_code == 1 ? "the game's success value, a normal exit" : "the game did not finish starting up");
        else if (r->crt_exit)
            lx_log("exit", "exit(%u) called by the game from sub_%08X: an error exit, not WinMain's return", r->exit_code, caller);
    }
    {
        hle_handle_stats_t handles;
        dsound_compat_counts_t audio;
        hle_handle_stats(&handles);
        dsound_compat_counts(&audio);
        r->at_stop.files = handles.files, r->at_stop.stream_views = handles.stream_views, r->at_stop.finds = handles.finds;
        r->at_stop.ddraw_surfaces = lx_ddraw_surface_count(), r->at_stop.audio_buffers = audio.buffers_live;
        r->at_stop.guest_threads = hle_guest_threads_live(), r->at_stop.smack_objects = smacker_open_count();
    }
    lx_shutdown_begin();
    r->quit_reason = (int)lx_shutdown_reason();
    r->host_ended_guest = lx_shutdown_forced_ends();
    r->windows_ended_by_host = lx_guest_quit_windows_ended();
    hle_retire_guest_threads();
    r->imports_reached = lx_reached_imports(&reached);
    r->modules = (unsigned)lx_module_count();
    for (size_t i = 0; i < lx_module_count(); i++) {
        r->module_functions += lx_module_at(i)->meta->function_count;
        r->dll_attach_count += lx_module_at(i)->attach_count;
    }
    lx_thread_detach();
    threads_ended = hle_join_guest_threads(THREAD_JOIN_MS);
    lx_thread_free(thread);
    hle_shutdown();
#ifdef JPT_LINUX_SDL_VIDEO
    lx_gamepad_log_summary();
    lx_gamepad_shutdown();
#endif
    lx_mouse_log_summary();
    fm_log_summary(log_frame_line);
    lx_telemetry_log_summary();
    lx_spine_log_import_profile();
    lx_memory_log_summary();
    lx_user32_set_ui_loop(NULL);
    lx_features_stop();
    lx_quick_guest_reset();
    lx_screen_window_close();
    lx_modules_reset();
    jpt_vpath_free(vp);
    jpt_custom_level_deactivate();
    r->cleanup_complete = threads_ended;
    if (threads_ended) gm_shutdown();
    else lx_log("boot", "guest memory stays mapped: a guest thread is still running");
    lx_shutdown_stopped();
    if (r->quit_reason != LX_QUIT_NONE)
        lx_log("quit", "stopped after %s: %s", lx_shutdown_reason_name((lx_quit_reason_t)r->quit_reason), r->host_ended_guest ? "the host ended the guest" : "the game left by itself");
    return status;
}
