/*
 * The Linux x86_64 executable's bring-up: reserve the guest's 4 GB window, lay out the installed game's image in it,
 * bind every import of the executable to the Linux HLE, and report what is implemented and what is not.
 *
 * --bootstrap-headless runs the lifted guest against the virtual window (no window, no audio); --run shows it in an SDL3
 * window (docs/LINUX.md). The default dry run only reports.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "engine_mode.h"
#include "guest_memory.h"
#include "host_os.h"
#include "guest_ptr.h"
#include "guest_thunks.h"
#include "jpt_app_identity.h"
#include "jpt_build_info.h"
#include "jpt_config.h"
#include "jpt_custom_level.h"
#include "jpt_fs.h"
#include "jpt_game_version.h"
#include "jpt_user_data.h"
#include "jpt_vpath.h"
#ifdef JPT_LINUX_LAUNCHER
#include "jpt_launcher.h"
#include "jpt_renderer.h"
#endif
#include "linux_abi.h"
#include "linux_args.h"
#ifdef JPT_LINUX_GUEST
#include "frame_metrics.h"
#include "jpt_sync.h"
#include "linux_advapi32.h"
#include "linux_boot.h"
#include "linux_host.h"
#endif
#include "linux_hle.h"
#include "linux_crash.h"
#include "linux_shutdown.h"
#include "linux_log.h"
#include "linux_paths.h"
#include "linux_selfcheck.h"
#include "linux_settings.h"
#include "linux_vulkan.h"

#define EXIT_SETUP 1
#define EXIT_UNIMPLEMENTED 3
#define EXIT_NO_RUN 4
#define EXIT_WATCHDOG 4 /* HOST_EXIT_WATCHDOG of the 32-bit host */
#define MAX_DLLS 32
/* jpt::UserDataOutcome, which the launcher reports on its About page. */
#define USER_DATA_PORTABLE 0
#define USER_DATA_EXPLICIT 6

typedef struct {
    char name[64];
    int imports, implemented, missing;
} dll_stat_t;

typedef struct {
    dll_stat_t dll[MAX_DLLS];
    int ndll;
    int missing_total;
} bind_report_t;

static dll_stat_t* stat_for(bind_report_t* r, const char* dll) {
    char lower[64];
    size_t n = 0;
    for (; dll[n] && n < sizeof lower - 1; n++) lower[n] = (char)((dll[n] >= 'A' && dll[n] <= 'Z') ? dll[n] + 32 : dll[n]);
    lower[n] = 0;
    for (int i = 0; i < r->ndll; i++)
        if (!strcmp(r->dll[i].name, lower)) return &r->dll[i];
    if (r->ndll == MAX_DLLS) return NULL;
    strcpy(r->dll[r->ndll].name, lower);
    return &r->dll[r->ndll++];
}

static uint32_t resolve_counting(const char* dll, const char* name, uint16_t ordinal, void* user) {
    bind_report_t* r = (bind_report_t*)user;
    dll_stat_t* s = stat_for(r, dll);
    uint32_t before = hle_missing_count(), va = hle_resolve(dll, name, ordinal, NULL);
    if (s) {
        s->imports++;
        if (hle_missing_count() != before) {
            s->missing++;
            r->missing_total++;
        } else if (name && hle_find(dll, name)) {
            s->implemented++;
        } else {
            s->missing++;
        }
    }
    return va;
}

static int find_guest_image(const lx_paths_t* paths, const char* version, jpt_vpath_t* vp, char* host, size_t cap) {
    char guest[JPT_PATH_MAX];
    snprintf(guest, sizeof guest, "C:\\versions\\%s\\guest.img", version);
    if (jpt_vpath_resolve(vp, guest, 0, host, cap) == JPT_VP_OK) return 1;
    if (jpt_vpath_resolve(vp, "C:\\guest.img", 0, host, cap) == JPT_VP_OK) return 1;
    if (jpt_vpath_resolve(vp, "C:\\trespass.exe", 0, host, cap) == JPT_VP_OK) {
        lx_log("boot", "no guest.img under %s: using trespass.exe as a development input", paths->game_dir);
        return 1;
    }
    return 0;
}

static void report(const bind_report_t* r, uint32_t bound) {
    int implemented = 0, total = 0;
    lx_log("bind", "%u imports bound to thunks, %d without an HLE implementation", bound, r->missing_total);
    for (int i = 0; i < r->ndll; i++) {
        lx_log("bind", "  %-14s %3d imports: %3d implemented, %3d missing", r->dll[i].name, r->dll[i].imports,
               r->dll[i].implemented, r->dll[i].missing);
        implemented += r->dll[i].implemented;
        total += r->dll[i].imports;
    }
    lx_log("bind", "%d of %d imports implemented", implemented, total);
}

#ifdef JPT_LINUX_GUEST
static void watchdog_fired(void* user) {
    (void)user;
    lx_log("watchdog", "the --watchdog time elapsed: ending the run");
    lx_log_close();
    _exit(EXIT_WATCHDOG);
}

static int status_exit_code(lx_boot_status_t status, const lx_boot_result_t* r) {
    switch (status) {
    case LX_BOOT_EXITED: return lx_boot_process_exit_code(r);
    case LX_BOOT_MISSING_IMPORT: return 20;
    case LX_BOOT_REACHED_USER32: return 21;
    case LX_BOOT_FATAL_ABI: return 30;
    case LX_BOOT_BAD_DISPATCH: return 31;
    case LX_BOOT_NOT_LIFTED: return 32;
    case LX_BOOT_FRAME_PRESENTED: return 0;
    case LX_BOOT_IDLE: return 22;
    case LX_BOOT_DATA_UNAVAILABLE: return 40;
    default: return EXIT_SETUP;
    }
}

static int boot_guest(const options_t* o, const lx_paths_t* paths, int window) {
    lx_boot_options_t options;
    lx_boot_result_t r;
    lx_boot_status_t status;
    lx_window_backend_t* backend = NULL;
    char settings_file[LX_PATH_MAX + 32];
#ifdef JPT_LINUX_SDL_VIDEO
    if (window) backend = lx_sdl_backend();
#endif
    lx_boot_options_init(&options, paths->game_dir, o->version, paths->user_root, paths->saves_dir, backend, window);
    options.play_videos = 1;
    options.use_gamepad = 1;
    options.use_features = 1;
    options.lifted_kernels = o->lifted_water;
    if (o->original_limits) engine_limits_keep_original();
    hle_advapi32_options(o->software_water, o->ddraw_cert_dialog, o->legacy_safemode);
    hle_set_guest_arguments(o->guest_args);
    if (o->perf_log) {
        host_perf_logging_enable();
        fm_set_detail(1);
    }
    if (o->watchdog_seconds && !jpt_timer_start(o->watchdog_seconds * 1000u, 0, watchdog_fired, NULL))
        lx_log("watchdog", "the watchdog timer could not start");
    lx_vk_set_cli_overrides(o->renderer, o->graphics_card);
    lx_vk_set_env_renderer(getenv("TRESPASSER_RENDERER"));
    snprintf(settings_file, sizeof settings_file, "%s/trespasser.ini", paths->launcher_dir);
    options.settings_file = settings_file;
    options.custom_level = &o->custom_level;
    status = lx_boot_headless(&options, &r);
    if (window && options.backend) options.backend->destroy(options.backend);
    printf("%s\n", lx_boot_status_name(status));
    lx_log("boot", "%s: %s (guest EIP 0x%08X, caller 0x%08X); imports %u/%u implemented, %u reached",
           lx_boot_status_name(status), r.detail, r.guest_eip, r.caller, r.imports_implemented, r.imports_total,
           r.imports_reached);
    lx_log_close();
#ifdef _WIN32
    /* A Vulkan session that had saved and closed everything could still fault while Windows unloaded its libraries. */
    if (lx_vk_uses_vulkan()) lx_crash_end_process(status_exit_code(status, &r));
#endif
    return status_exit_code(status, &r);
}
#endif

#if defined(JPT_LINUX_GUEST) && defined(JPT_LINUX_SDL_VIDEO)
#ifdef JPT_LINUX_LAUNCHER
static void launcher_log(const char* line) { lx_log("launcher", "%s", line); }

static jpt_launcher_result_t run_launcher(options_t* o, const lx_paths_t* paths, const char* settings_file) {
    jpt_launcher_config_t config;
    memset(&config, 0, sizeof config);
    config.game_dir = paths->game_dir;
    config.user_dir = paths->user_root;
    config.saves_dir = paths->saves_dir;
    config.logs_dir = paths->logs_dir;
    config.log_file = lx_log_path();
    config.settings_file = settings_file;
    config.user_data_outcome = o->user_root || getenv("TRESPASSER_USER_DATA_ROOT") ? USER_DATA_EXPLICIT : USER_DATA_PORTABLE;
    config.force_show = o->force_launcher && !o->skip_launcher;
    config.skip_once = o->skip_launcher;
    config.launcher_renderer = o->launcher_renderer;
    config.log = launcher_log;
    config.custom_level = &o->custom_level;
    return jpt_launcher_run(&config);
}
#endif

/* The version to run: --version, else the launcher's choice, among those this executable carries a lift for. With no
 * installed version at all the development layout (a guest image directly in the game folder) stays usable. */
static void choose_version(options_t* o, lx_paths_t* paths, const char* settings_file) {
    jpt_config_t config;
    char dir[JPT_PATH_MAX], saves[LX_PATH_MAX];
    const jpt_game_version_t* version = NULL;
    const char* wanted;
    jpt_config_defaults(&config);
    jpt_config_load(settings_file, &config);
    wanted = o->version_given ? o->version : config.game_version;
    if (!jpt_game_version_resolve(paths->game_dir, wanted, 1, dir, sizeof dir, &version)) {
        lx_log("game-version", "no installed version this build can run in %s: using %s as a development layout", paths->game_dir,
               o->version);
        return;
    }
    if (wanted[0] && strcasecmp(wanted, version->id))
        lx_log("game-version", "the selected version %s is not installed or this build cannot run it: %s is used", wanted, version->id);
    o->version = version->id;
    snprintf(paths->game_dir, sizeof paths->game_dir, "%s", dir);
    if (jpt_game_version_saves_dir(paths->user_root, paths->saves_dir, version, saves, sizeof saves) &&
        strcmp(saves, paths->saves_dir) && jpt_make_dirs(saves))
        strcpy(paths->saves_dir, saves);
    lx_log("game-version", "%s, build %d, %s, from %s; saves in %s", version->label, version->build, version->language, dir,
           paths->saves_dir);
}

static int play(options_t* o, lx_paths_t* paths) {
    char settings_file[LX_PATH_MAX + 32];
    snprintf(settings_file, sizeof settings_file, "%s/trespasser.ini", paths->launcher_dir);
    if (jpt_config_migrate(settings_file)) lx_log("Linux settings", "%s: the earlier launcher's defaults were reset once", settings_file);
    if (jpt_config_migrate_language(settings_file))
        lx_log("Linux settings", "%s: the earlier game text and subtitle language settings became language", settings_file);
#ifdef JPT_LINUX_LAUNCHER
    const jpt_launcher_result_t launched = run_launcher(o, paths, settings_file);
    if (launched != JPT_LAUNCHER_PLAY) {
        lx_log("boot", launched == JPT_LAUNCHER_FAILED ? "the launcher could not open: the game was not started"
                                                       : "the launcher was closed without starting the game");
        lx_log_close();
        return launched == JPT_LAUNCHER_FAILED ? EXIT_SETUP : 0;
    }
#endif
    choose_version(o, paths, settings_file);
    lx_settings_set_overrides(o->override_key, o->override_value, o->override_count);
    return boot_guest(o, paths, 1);
}
#endif

#ifdef JPT_LINUX_LAUNCHER
static int analyze_custom_levels(const options_t* o, const lx_paths_t* paths) {
    char dir[JPT_PATH_MAX], data[JPT_PATH_MAX + 8];
    const jpt_game_version_t* version = NULL;
    const int installed = jpt_game_version_resolve(paths->game_dir, "", 1, dir, sizeof dir, &version);
    if (installed) snprintf(data, sizeof data, "%s/data", dir);
    if (o->analyze_all) return jpt_analyze_custom_levels(o->analyze_all, installed ? data : NULL, o->analyze_report, o->analyze_json);
    return jpt_analyze_custom_level(o->analyze, installed ? data : NULL, o->analyze_json);
}
#endif

#if defined(_WIN32) && defined(JPT_LINUX_LAUNCHER)
static void user_data_line(const char* line) { lx_log("user-data", "%s", line); }

/* An older "user" folder moves into user_data before anything else touches it, as the 32-bit releases did. */
static int select_user_data(const options_t* o, lx_paths_t* paths, jpt_user_data_t* user) {
    if (!jpt_user_data_select(o->user_root, NULL, user) || !user->writable) return 0;
    snprintf(paths->user_root, sizeof paths->user_root, "%s", user->root);
    snprintf(paths->launcher_dir, sizeof paths->launcher_dir, "%s", user->launcher_dir);
    snprintf(paths->saves_dir, sizeof paths->saves_dir, "%s", user->saves_dir);
    snprintf(paths->cache_dir, sizeof paths->cache_dir, "%s", user->cache_dir);
    return 1;
}
#endif

static int startup_failed(const char* message) {
    if (lx_log_fd() < 0) hos_show_startup_error(message);
    return EXIT_SETUP;
}

int main(int argc, char** argv) {
    options_t o;
    lx_paths_t paths;
    char exe[PATH_MAX], err[256], image_path[JPT_PATH_MAX], map_err[128];
    ssize_t n;
    jpt_vpath_t* vp;
    gm_image_t img;
    bind_report_t rep;
    uint32_t bound = 0;
    char reason[JPT_PATH_MAX + 64];
    const char* requested_log;
    int run, parsed, unresolved;
#if defined(_WIN32) && defined(JPT_LINUX_LAUNCHER)
    jpt_user_data_t user;
#endif

    hos_harden_dll_search();
    requested_log = lx_args_log_file(argc, argv);
    if (requested_log && !lx_log_open(NULL, requested_log)) {
        snprintf(reason, sizeof reason, "cannot write the log file %s", requested_log);
        lx_log("startup", "%s", reason);
        return startup_failed(reason);
    }
    parsed = lx_args_parse(argc, argv, &o, &run);
    if (parsed) return parsed == LX_ARGS_HELP ? 0 : startup_failed(lx_args_error());
    if (o.build_info) return lx_build_info_print();
    if (o.self_check) return lx_selfcheck_run();
#ifndef JPT_LINUX_LAUNCHER
    if (o.analyze || o.analyze_all) return fprintf(stderr, "trespasser_recomp: this build has no launcher to analyze a custom level\n"), EXIT_SETUP;
#endif
    jpt_app_identity_apply(JPT_BUILD_VERSION);
#ifdef __APPLE__
    {
        uint32_t sz = sizeof exe;
        if (_NSGetExecutablePath(exe, &sz) != 0) exe[0] = 0;
        (void)n;
    }
#else
    n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[n > 0 ? n : 0] = 0;
#endif
    if (!lx_paths_resolve(&paths, exe, o.game, o.user_root, o.log_dir, err, sizeof err)) {
        lx_log("startup", "%s", err);
        return startup_failed(err);
    }
#if defined(_WIN32) && defined(JPT_LINUX_LAUNCHER)
    memset(&user, 0, sizeof user);
    if (!select_user_data(&o, &paths, &user)) {
        const char* message = user.message[0] ? user.message : "the user data folder's path is too long for the game";
        lx_log("startup", "%s", message);
        return startup_failed(message);
    }
#endif
    if (!lx_paths_prepare(&paths, err, sizeof err)) {
        lx_log("startup", "%s", err);
        return startup_failed(err);
    }
#ifdef JPT_LINUX_LAUNCHER
    if (o.analyze || o.analyze_all) return analyze_custom_levels(&o, &paths);
#endif
    if (!lx_log_open(paths.logs_dir, o.log_file)) {
        snprintf(reason, sizeof reason, "cannot create a log in %s", paths.logs_dir);
        lx_log("startup", "%s", reason);
        return startup_failed(reason);
    }
    lx_crash_set_build(JPT_BUILD_VERSION, JPT_BUILD_GIT_COMMIT, JPT_BUILD_GIT_DIRTY);
    lx_crash_install();
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 1);
    lx_shutdown_install_signals();
    lx_log("boot", "%s host, %d-bit process", HOS_PLATFORM, (int)(sizeof(void*) * 8));
    lx_log("boot", "mode %s, program folder %s", lx_args_mode(&o), paths.port_dir);
    lx_log("boot", "game %s, user data %s, log %s", paths.game_dir, paths.user_root, lx_log_path());
#if defined(_WIN32) && defined(JPT_LINUX_LAUNCHER)
    lx_log("boot", "%s%s", user.warning ? "WARNING: " : "", user.message);
    jpt_carry_user_files(paths.game_dir, paths.saves_dir, user_data_line);
#endif

#ifdef JPT_LINUX_GUEST
    if (o.bootstrap) return boot_guest(&o, &paths, 0);
#ifdef JPT_LINUX_SDL_VIDEO
    if (!o.dry_run_asked) return play(&o, &paths);
#endif
#else
    if (o.bootstrap) {
        lx_log("boot", "--bootstrap-headless needs the lifted guest: configure with JPT_LINUX_LIFTED=ON");
        return EXIT_SETUP;
    }
#endif
    vp = jpt_vpath_new();
    {
        char version_dir[JPT_PATH_MAX];
        const jpt_game_version_t* v = jpt_game_version_by_id(o.version);
        const char* mount_dir = (v && jpt_game_version_installed(paths.game_dir, v, version_dir, sizeof version_dir))
                                    ? version_dir
                                    : paths.game_dir;
        if (!vp || !jpt_vpath_mount(vp, 'C', mount_dir)) {
            lx_log("boot", "cannot map the game folder");
            return EXIT_SETUP;
        }
    }
    if (!find_guest_image(&paths, o.version, vp, image_path, sizeof image_path)) {
        lx_log("boot", "no guest image for %s under %s (versions/%s/guest.img)", o.version, paths.game_dir, o.version);
        return EXIT_SETUP;
    }
    if (!gm_init(0, 0) || !ht_init()) {
        lx_log("boot", "cannot reserve the guest's 4 GB address space");
        return EXIT_SETUP;
    }
    if (gm_pe_map(image_path, GM_PE_PREFERRED, 0, &img, map_err, sizeof map_err) != 0) {
        lx_log("boot", "cannot map %s: %s", image_path, map_err);
        return EXIT_SETUP;
    }
    lx_log("boot", "guest image 0x%08X-0x%08X, entry 0x%08X, guest window at host %p", img.base, img.base + img.span,
           img.entry, (void*)gm_base());

    hle_init(vp, img.base, "C:\\trespass.exe");
    memset(&rep, 0, sizeof rep);
    unresolved = gm_pe_bind(&img, resolve_counting, &rep, &bound);
    report(&rep, bound);
    if (unresolved) lx_log("bind", "%d imports could not be bound at all", unresolved);

    if (run) {
        lx_log("boot", "--run needs the lifted guest and the SDL3 video subsystem: configure with JPT_LINUX_LIFTED=ON and "
                       "JPT_LINUX_SDL_VIDEO=ON (docs/LINUX.md)");
        return EXIT_NO_RUN;
    }
    lx_log("boot", "dry run complete: %d imports have no HLE implementation; a call to one stops the game with a report naming it", rep.missing_total);
    hle_shutdown();
    jpt_vpath_free(vp);
    gm_shutdown();
    lx_log_close();
    return rep.missing_total || unresolved ? EXIT_UNIMPLEMENTED : 0;
}
