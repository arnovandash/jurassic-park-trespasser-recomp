#include "guest_abi.h"
#include "guest_features.h"
#include "jpt_custom_level.h"

static int s_enabled;

void skip_intro_configure(int enabled) { s_enabled = enabled != 0; }

/* The game's own NoVideo branch: one message pumped, Play returns 1 and the caller goes on as after the video. */
int skip_intro_try(const char* guest_name, int video_test_request, recomp_func_t lifted) {
    intro_video_t video = intro_video_of(guest_name);
    const int ending = !video_test_request && is_ending_video(guest_name) && jpt_custom_level_skips_ending();
    const int package_off = !video_test_request && video == INTRO_NEW_GAME && jpt_custom_level_skips_new_game_movie();
    if (!ending && !package_off && !skip_intro_applies(s_enabled, video, video_test_request)) return 0;
    guest_skip_video(1);
    lifted();
    guest_skip_video(0);
    if (ending) {
        host_log("video", "win.smk skipped: the custom level turns it off");
        return 1;
    }
    host_log("video", "%s skipped (%s): the game's own no-video path, %s", intro_video_name(video),
             package_off ? "NewGameMovie=0 of the package" : "Skip Intro",
             video == INTRO_STARTUP ? "the main menu follows" : "the level loads next");
    if (g_eax != 1) host_log("video", "warning: Play returned %u for the skipped %s", g_eax, intro_video_name(video));
    return 1;
}
