#ifndef LINUX_ARGS_H
#define LINUX_ARGS_H

#include "jpt_custom_level.h"

#define LX_ARGS_OK 0
#define LX_ARGS_BAD 1
#define LX_ARGS_HELP 2
#define LX_MAX_OVERRIDES 32

typedef struct {
    const char* game;
    const char* user_root;
    const char* log_dir;
    const char* log_file;
    const char* version;
    const char* renderer;
    const char* graphics_card;
    int dry_run;
    int bootstrap;
    int lifted_water;
    int original_limits;
    int build_info, self_check, analyze_json;
    const char* analyze;
    const char *analyze_all, *analyze_report;
    int dry_run_asked, force_launcher, skip_launcher, version_given;
    const char* launcher_renderer;
    const char* override_key[LX_MAX_OVERRIDES];
    const char* override_value[LX_MAX_OVERRIDES];
    int override_count;
    int software_water, ddraw_cert_dialog, legacy_safemode, perf_log;
    unsigned watchdog_seconds;
    char guest_args[260];
    jpt_custom_level_request_t custom_level;
} options_t;

int lx_args_parse(int argc, char** argv, options_t* o, int* run);
const char* lx_args_log_file(int argc, char** argv);
const char* lx_args_mode(const options_t* o);
const char* lx_args_error(void);

#endif
