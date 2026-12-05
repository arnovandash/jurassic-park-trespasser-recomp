/* The 64-bit host's command line and its earliest logging: the argument list build.ps1 passes, the stray argument that made
 * the Windows AMD64 program exit with code 1 before any log existed, the requested log file opened before the arguments are
 * parsed, and the cause of a refused command line landing in it. Headless; only a folder of its own under TMPDIR. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jpt_fs.h"
#include "jpt_user_data.h"
#include "linux_args.h"
#include "linux_log.h"
#include "temp_tree.h"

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

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static int parse(char** argv, int argc, options_t* o, int* run) { return lx_args_parse(argc, argv, o, run); }

static void test_build_script_command_line(void) {
    char* good[] = { "trespasser_recomp.exe", "--run", "--log-file", "C:/repo/build/logs/trespasser_recomp_578.log", "--game",
                     "C:/repo/game", "--user_data_root", "C:/repo/build/user_data" };
    char* stray[] = { "trespasser_recomp.exe", "--run", "--log-file", "C:/repo/build/logs/trespasser_recomp_578.log", "--game",
                      "C:/repo/game", "--user_data_root", "C:/repo/build/user_data", "True" };
    options_t o;
    int run;
    CHECK(parse(good, COUNT(good), &o, &run) == LX_ARGS_OK, "the arguments build.ps1 passes are accepted");
    CHECK(run == 1 && !o.skip_launcher, "--run is accepted and does not skip the launcher, as on Windows x86");
    CHECK(o.game && !strcmp(o.game, "C:/repo/game"), "--game is kept");
    CHECK(o.user_root && !strcmp(o.user_root, "C:/repo/build/user_data"), "--user_data_root is kept");
    CHECK(o.log_file && strstr(o.log_file, "trespasser_recomp_578.log"), "--log-file is kept");
    CHECK(!strcmp(lx_args_mode(&o), "launcher"), "build.ps1 -Run opens the launcher (%s)", lx_args_mode(&o));
    CHECK(parse(stray, COUNT(stray), &o, &run) == LX_ARGS_BAD, "a stray True is refused");
    CHECK(!strcmp(lx_args_error(), "unknown option True"), "the refusal names the argument (%s)", lx_args_error());
}

static void test_forms_and_modes(void) {
    char* equals[] = { "x", "--game=C:/g", "--user_data_root=C:/u", "--log-file=C:/l.log", "--vsync", "1" };
    char* none[] = { "x" };
    char* dry[] = { "x", "--dry-run" };
    char* boot[] = { "x", "--bootstrap-headless" };
    char* launcher[] = { "x", "--launcher" };
    char* skip[] = { "x", "--run", "--skip-launcher" };
    char* help[] = { "x", "--help" };
    char* version[] = { "x", "--run", "--version", "es-117" };
    char* lonely[] = { "x", "--game" };
    char* renderer[] = { "x", "--launcher-renderer", "nonsense" };
    char* quality[] = { "x", "--render-resolution", "auto", "--texture-filter=anisotropic" };
    options_t o;
    int run;
    CHECK(parse(equals, COUNT(equals), &o, &run) == LX_ARGS_OK, "--name=value forms are accepted");
    CHECK(!strcmp(o.game, "C:/g") && !strcmp(o.user_root, "C:/u") && !strcmp(o.log_file, "C:/l.log"), "the = forms are read");
    CHECK(o.override_count == 1, "a setting option becomes one override");
    CHECK(parse(none, COUNT(none), &o, &run) == LX_ARGS_OK && !run, "no argument is no --run");
    CHECK(!strcmp(lx_args_mode(&o), "launcher"), "no mode option opens the launcher");
    CHECK(parse(dry, COUNT(dry), &o, &run) == LX_ARGS_OK && !strcmp(lx_args_mode(&o), "dry-run"), "--dry-run");
    CHECK(parse(boot, COUNT(boot), &o, &run) == LX_ARGS_OK && !strcmp(lx_args_mode(&o), "bootstrap-headless"), "--bootstrap-headless");
    CHECK(parse(launcher, COUNT(launcher), &o, &run) == LX_ARGS_OK && o.force_launcher, "--launcher");
    CHECK(parse(skip, COUNT(skip), &o, &run) == LX_ARGS_OK && o.skip_launcher && !strcmp(lx_args_mode(&o), "game, launcher skipped once"),
          "--skip-launcher is the direct start");
    CHECK(parse(help, COUNT(help), &o, &run) == LX_ARGS_HELP, "--help is not an error");
    CHECK(parse(version, COUNT(version), &o, &run) == LX_ARGS_OK && o.version_given && !strcmp(o.version, "es-117"), "--version");
    CHECK(parse(lonely, COUNT(lonely), &o, &run) == LX_ARGS_BAD, "a value option without its value is refused");
    CHECK(parse(renderer, COUNT(renderer), &o, &run) == LX_ARGS_BAD && strstr(lx_args_error(), "--launcher-renderer"),
          "a launcher renderer the platform does not offer is refused with its name (%s)", lx_args_error());
    CHECK(parse(quality, COUNT(quality), &o, &run) == LX_ARGS_OK && o.override_count == 2 &&
              !strcmp(o.override_value[0], "original") && !strcmp(o.override_value[1], "anisotropic16"),
          "--render-resolution and --texture-filter override their settings, with the x86 spellings");
}

/* Every option of the v0.1.6 parser: its updater restarts the new program with the old command line and --launcher. */
static void test_published_x86_command_line(void) {
    char* all[] = { "x", "--run", "--dry-run", "--renderer", "d3d11", "--aspect-ratio", "16:9", "--msaa", "4", "--vsync", "1",
                    "--display-mode", "windowed", "--monitor", "1", "--window-size", "1280x720", "--presentation", "fit",
                    "--show-fps", "1", "--skip-intro", "1", "--video-subtitles", "1", "--ambient-occlusion", "off",
                    "--threaded-rendering", "1", "--frame-queue", "2", "--low-latency", "1", "--fps-limit", "60",
                    "--performance-optimizations", "1", "--world-detail", "original", "--shader-cache", "1",
                    "--bindless-textures", "0", "--render-resolution", "auto", "--texture-filter", "point",
                    "--ddraw", "compat", "--ddraw-cert-dialog", "--software-water", "--legacy-safemode-dialog",
                    "--original-engine-limits", "--debug-d3d-output", "errors", "--lifted-water", "--perf-log",
                    "--watchdog", "90", "--native-trace", "--callbacks", "--launcher", "--", "-first", "second" };
    char* bad[] = { "x", "--ddraw", "other" };
    options_t o;
    int run;
    CHECK(parse(all, COUNT(all), &o, &run) == LX_ARGS_OK, "every v0.1.6 option is accepted (%s)", lx_args_error());
    CHECK(o.software_water && o.ddraw_cert_dialog && o.legacy_safemode && o.perf_log && o.watchdog_seconds == 90,
          "the registry and diagnostic options are kept");
    CHECK(o.lifted_water && o.original_limits && o.force_launcher, "and the ones both programs share");
    CHECK(!strcmp(o.guest_args, "-first second"), "the game's arguments follow -- (%s)", o.guest_args);
    CHECK(o.override_count && !strcmp(o.override_value[o.override_count - 1], "nearest"), "point filtering is nearest");
    CHECK(parse(bad, COUNT(bad), &o, &run) == LX_ARGS_BAD, "an unknown DirectDraw mode is refused, as on x86");
}

static void test_requested_log_file(void) {
    char* given[] = { "x", "--run", "--log-file", "C:/a.log", "--game", "G" };
    char* equals[] = { "x", "--log-file=C:/b.log" };
    char* missing[] = { "x", "--run", "--log-file" };
    char* absent[] = { "x", "--run" };
    const char* found = lx_args_log_file(COUNT(given), given);
    CHECK(found && !strcmp(found, "C:/a.log"), "the log file is found before the arguments are parsed");
    found = lx_args_log_file(COUNT(equals), equals);
    CHECK(found && !strcmp(found, "C:/b.log"), "--log-file=FILE is found");
    CHECK(!lx_args_log_file(COUNT(missing), missing), "a --log-file with no value asks for nothing");
    CHECK(!lx_args_log_file(COUNT(absent), absent), "no --log-file asks for nothing");
}

static int read_file(const char* path, char* out, size_t cap) {
    FILE* f = fopen(path, "rb");
    size_t n;
    if (!f) return 0;
    n = fread(out, 1, cap - 1, f);
    out[n] = 0;
    fclose(f);
    return 1;
}

static void test_refusal_reaches_the_log(void) {
    char root[JPT_PATH_MAX], log[JPT_PATH_MAX + 16], text[4096];
    const char* tmp = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    char* argv[] = { "trespasser_recomp.exe", "--run", "--log-file", log, "True" };
    options_t o;
    int run;
    snprintf(root, sizeof root, "%s/jpt_startup_%d", tmp, (int)getpid());
    snprintf(log, sizeof log, "%s/early.log", root);
    CHECK(jpt_make_dirs(root), "the test folder is made");
    CHECK(lx_log_fd() < 0, "no log is open yet");
    CHECK(lx_log_open(NULL, lx_args_log_file(COUNT(argv), argv)), "the requested log opens before the arguments are parsed");
    CHECK(lx_log_fd() >= 0, "a log is open, so a refusal needs no dialog");
    CHECK(parse(argv, COUNT(argv), &o, &run) == LX_ARGS_BAD, "the command line is refused");
    lx_log_close();
    CHECK(read_file(log, text, sizeof text), "the log file exists");
    CHECK(strstr(text, "[startup] unknown option True"), "the cause is in the log: %s", text);
    CHECK(!lx_log_open(NULL, ""), "an empty log file name is refused");
    CHECK(temp_tree_remove(root), "the test folder is removed");
}

int main(void) {
    test_build_script_command_line();
    test_forms_and_modes();
    test_published_x86_command_line();
    test_requested_log_file();
    test_refusal_reaches_the_log();
    printf("linux_startup_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
