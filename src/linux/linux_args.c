#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_os.h"
#include "jpt_config.h"
#include "jpt_renderer.h"
#include "linux_args.h"
#include "linux_log.h"

/* The command-line spellings of the settings the launcher saves; each one overrides the settings file for this run. */
static const struct {
    const char* option;
    const char* key;
} k_setting_options[] = {
    { "--render-resolution", JPT_KEY_RENDER_RESOLUTION },
    { "--texture-filter", JPT_KEY_TEXTURE_FILTER },
    { "--aspect-ratio", JPT_KEY_ASPECT_RATIO },       { "--msaa", JPT_KEY_MSAA },
    { "--vsync", JPT_KEY_VSYNC },                     { "--display-mode", JPT_KEY_DISPLAY_MODE },
    { "--monitor", JPT_KEY_MONITOR },                 { "--window-size", JPT_KEY_WINDOW_SIZE },
    { "--presentation", JPT_KEY_PRESENTATION },       { "--show-fps", JPT_KEY_SHOW_FPS },
    { "--skip-intro", JPT_KEY_SKIP_INTRO },           { "--video-subtitles", JPT_KEY_VIDEO_SUBTITLES },
    { "--ambient-occlusion", JPT_KEY_AMBIENT_OCCLUSION },
    { "--threaded-rendering", JPT_KEY_THREADED_RENDERING },
    { "--frame-queue", JPT_KEY_FRAME_QUEUE },
    { "--low-latency", JPT_KEY_LOW_LATENCY },
    { "--fps-limit", JPT_KEY_FPS_LIMIT },
    { "--performance-optimizations", JPT_KEY_PERFORMANCE_OPTIMIZATIONS },
    { "--world-detail", JPT_KEY_WORLD_DETAIL },
    { "--shader-cache", JPT_KEY_SHADER_CACHE },
    { "--bindless-textures", JPT_KEY_BINDLESS_TEXTURES },
};

static char s_error[200];

static int args_error(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_error, sizeof s_error, fmt, args);
    va_end(args);
    lx_log("startup", "%s", s_error);
    return LX_ARGS_BAD;
}

const char* lx_args_error(void) { return s_error; }

static void usage(void) {
    printf("usage: trespasser_recomp [options]\n"
           "  With no mode option the launcher opens, then the game starts in an SDL3 window.\n"
           "  --game DIR             the installed game (default: game/ next to the program, or TRESPASSER_GAME_DIR)\n"
           "  --version ID           the game version folder under DIR/versions (default: the launcher's choice)\n"
           "  --user_data_root DIR   saves, settings and caches (default: user_data/ next to the program,\n"
           "                         or TRESPASSER_USER_DATA_ROOT)\n"
           "  --log-dir DIR          the log folder (default: logs/ next to the program, or TRESPASSER_LOG_DIR)\n"
           "  --log-file FILE        append to FILE instead of the next numbered log\n"
           "  --launcher             show the launcher even when it is turned off\n"
           "  --skip-launcher        skip the launcher once (unless the game files are not ready)\n"
           "  --launcher-renderer NAME  what draws the launcher's own window, for this run only: auto, software (needs no\n"
           "                         graphics driver). The game's renderer does not change\n"
           "  --dry-run              lay out the guest, bind the imports, report, stop\n"
           "  --bootstrap-headless   run the lifted entry point with no window and no audio until the first import with no\n"
           "                         implementation, and report it\n"
           "  --run                  accepted as by the Windows x86 program: the launcher still opens\n"
           "  --lifted-water         run the lifted water, occlusion and polygon-submission functions (comparison)\n"
           "  --original-engine-limits  keep the 1998 draw distance, LOD, texture sizes and texture memory\n"
           "  --software-water       keep the software water with the hardware renderer\n"
           "  --ddraw-cert-dialog    show the game's own DirectDraw certification dialog\n"
           "  --legacy-safemode-dialog  keep the game's own crash flag and Safe Mode prompt\n"
           "  --perf-log             also write the performance detail\n"
           "  --watchdog SECONDS     end the run after this long, for automated checks\n"
           "  -- ARGUMENTS           passed to the game\n"
           "  --renderer NAME        select renderer: auto, vulkan, software (default: auto)\n"
           "  --graphics-card ID     select Vulkan GPU by label, stable vendor:device:uuid ID, or auto\n"
           "  --render-resolution, --texture-filter,\n"
           "  --aspect-ratio, --msaa, --vsync, --display-mode, --monitor, --window-size, --presentation, --show-fps,\n"
           "  --performance-optimizations, --world-detail, --fps-limit,\n"
           "  --threaded-rendering, --frame-queue, --low-latency, --shader-cache, --bindless-textures (debugging),\n"
           "  --skip-intro, --video-subtitles, --ambient-occlusion VALUE   override that setting for this run\n"
           "  --build-info           print what this binary was built from (JSON), nothing else\n"
           "  --self-check           prove which features this binary holds (JSON); no window, no audio, no log, no guest code\n"
           "  --analyze-custom-level PACKAGE [--json]  print what the Custom Levels import makes of a ZIP, 7z, RAR or folder; nothing\n"
           "                         is installed\n"
           "  --analyze-custom-levels FOLDER [--report FOLDER] [--json]  the same for every package below a folder, with totals\n"
           "  --help\n");
}

static const char* argument_of(int* i, int argc, char** argv, const char* name) {
    size_t n = strlen(name);
    if (!strncmp(argv[*i], name, n) && argv[*i][n] == '=') return argv[*i] + n + 1;
    if (!strcmp(argv[*i], name) && *i + 1 < argc) return argv[++*i];
    return NULL;
}

static int add_override(options_t* o, const char* key, const char* value) {
    if (o->override_count == LX_MAX_OVERRIDES) return 0;
    if (!strcmp(key, JPT_KEY_RENDER_RESOLUTION) && !strcmp(value, "auto")) value = "original";
    if (!strcmp(key, JPT_KEY_TEXTURE_FILTER) && !strcmp(value, "anisotropic")) value = "anisotropic16";
    if (!strcmp(key, JPT_KEY_TEXTURE_FILTER) && !strcmp(value, "point")) value = "nearest";
    o->override_key[o->override_count] = key;
    o->override_value[o->override_count++] = value;
    return 1;
}

static int add_guest_argument(options_t* o, const char* arg) {
    const size_t used = strlen(o->guest_args), n = strlen(arg);
    if (used + n + 2 > sizeof o->guest_args) return 0;
    snprintf(o->guest_args + used, sizeof o->guest_args - used, "%s%s", used ? " " : "", arg);
    return 1;
}

/* The 32-bit releases' diagnostics: their updater restarts this program with the player's old arguments, so none is refused. */
static int legacy_option(int* i, int argc, char** argv, options_t* o) {
    const char* v;
    if (!strcmp(argv[*i], "--software-water")) o->software_water = 1;
    else if (!strcmp(argv[*i], "--ddraw-cert-dialog")) o->ddraw_cert_dialog = 1;
    else if (!strcmp(argv[*i], "--legacy-safemode-dialog")) o->legacy_safemode = 1;
    else if (!strcmp(argv[*i], "--perf-log")) o->perf_log = 1;
    else if ((v = argument_of(i, argc, argv, "--watchdog")) != NULL) o->watchdog_seconds = (unsigned)strtoul(v, NULL, 0);
    else if (!strcmp(argv[*i], "--native-trace") || !strcmp(argv[*i], "--callbacks"))
        lx_log("startup", "%s traces the 32-bit program's native calls; the 64-bit program has none", argv[*i]);
    else if ((v = argument_of(i, argc, argv, "--debug-d3d-output")) != NULL)
        lx_log("startup", "--debug-d3d-output %s: not available in this program", v);
    else if ((v = argument_of(i, argc, argv, "--ddraw")) != NULL) {
        if (strcmp(v, "compat") && strcmp(v, "system")) return args_error("--ddraw needs compat or system"), -1;
        if (!strcmp(v, "system")) lx_log("startup", "--ddraw system: this program always draws through its own DirectDraw");
    } else {
        return 0;
    }
    return 1;
}

int lx_args_parse(int argc, char** argv, options_t* o, int* run) {
    memset(o, 0, sizeof *o);
    o->version = "en-116";
    o->dry_run = 1;
    *run = 0;
    for (int i = 1; i < argc; i++) {
        const char* v;
        size_t k;
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) return usage(), LX_ARGS_HELP;
        for (k = 0; k < sizeof k_setting_options / sizeof k_setting_options[0]; k++)
            if ((v = argument_of(&i, argc, argv, k_setting_options[k].option)) != NULL) break;
        if (k < sizeof k_setting_options / sizeof k_setting_options[0]) {
            if (!add_override(o, k_setting_options[k].key, v)) return args_error("too many setting options");
            continue;
        }
        if (!strcmp(argv[i], "--dry-run")) o->dry_run = o->dry_run_asked = 1;
        else if (!strcmp(argv[i], "--run")) *run = 1;
        else if (!strcmp(argv[i], "--lifted-water")) o->lifted_water = 1;
        else if (!strcmp(argv[i], "--original-engine-limits")) o->original_limits = 1;
        else if (!strcmp(argv[i], "--launcher")) o->force_launcher = 1;
        else if (!strcmp(argv[i], "--skip-launcher")) o->skip_launcher = 1;
        else if (!strcmp(argv[i], "--bootstrap-headless")) o->bootstrap = 1;
        else if (!strcmp(argv[i], "--build-info")) o->build_info = 1;
        else if (!strcmp(argv[i], "--self-check")) o->self_check = 1;
        else if (!strcmp(argv[i], "--json")) o->analyze_json = 1;
        else if ((v = argument_of(&i, argc, argv, "--analyze-custom-level")) != NULL) o->analyze = v;
        else if ((v = argument_of(&i, argc, argv, "--analyze-custom-levels")) != NULL) o->analyze_all = v;
        else if ((v = argument_of(&i, argc, argv, "--report")) != NULL) o->analyze_report = v;
        else if ((v = argument_of(&i, argc, argv, "--game")) != NULL) o->game = v;
        else if ((v = argument_of(&i, argc, argv, "--version")) != NULL) o->version = v, o->version_given = 1;
        else if ((v = argument_of(&i, argc, argv, "--user_data_root")) != NULL) o->user_root = v;
        else if ((v = argument_of(&i, argc, argv, "--log-dir")) != NULL) o->log_dir = v;
        else if ((v = argument_of(&i, argc, argv, "--log-file")) != NULL) o->log_file = v;
        else if ((v = argument_of(&i, argc, argv, "--renderer")) != NULL) o->renderer = v;
        else if ((v = argument_of(&i, argc, argv, "--launcher-renderer")) != NULL) {
            if (!jpt_launcher_renderer_valid(v, HOS_IS_WINDOWS))
                return args_error("--launcher-renderer needs auto, software%s", HOS_IS_WINDOWS ? " or direct3d11" : "");
            o->launcher_renderer = v;
        }
        else if ((v = argument_of(&i, argc, argv, "--graphics-card")) != NULL) o->graphics_card = v;
        else if (!strcmp(argv[i], "--")) {
            for (i++; i < argc; i++)
                if (!add_guest_argument(o, argv[i])) return args_error("the game's arguments are too long");
        } else {
            const int legacy = legacy_option(&i, argc, argv, o);
            if (!legacy) args_error("unknown option %s", argv[i]);
            if (legacy <= 0) return usage(), LX_ARGS_BAD;
        }
    }
    return 0;
}


const char* lx_args_log_file(int argc, char** argv) {
    static const char name[] = "--log-file";
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], name, sizeof name - 1) && argv[i][sizeof name - 1] == '=') return argv[i] + sizeof name;
        if (!strcmp(argv[i], name) && i + 1 < argc) return argv[i + 1];
    }
    return NULL;
}

const char* lx_args_mode(const options_t* o) {
    if (o->bootstrap) return "bootstrap-headless";
    if (o->dry_run_asked) return "dry-run";
    return o->skip_launcher ? "game, launcher skipped once" : "launcher";
}
