/* The 64-bit host's gameplay display, through the layers the game talks to: the registry's Width/Height, the DirectDraw mode list and
 * SetDisplayMode, with the widescreen steps done the way linux_features does them. The sizes follow the x86 host's plan. */
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>

#include "jpt_config.h"
#include "jpt_user_data.h"
#include "linux_advapi32.h"
#include "linux_ddraw.h"
#include "linux_display.h"
#include "linux_settings.h"
#include "linux_user32.h"
#include "linux_window.h"
#include "linux_win32_harness.h"
#include "temp_tree.h"

#define DDERR_INVALIDMODE 0x88760078u
#define MODE_LIMIT 20u

enum { DD_ENUMMODES = 8, DD_SETCOOP = 20, DD_SETMODE = 21 };

static uint32_t s_dd, s_hwnd, s_key;
static char s_user[1024];

static uint32_t query_dword(const char* name) {
    const uint32_t out = g_scratch + 0x800, size = g_scratch + 0x804, type = g_scratch + 0x808;
    gp_write_u32(out, 0xFFFFFFFFu);
    gp_write_u32(size, 4);
    if (api("advapi32.dll", "RegQueryValueExA", 6, s_key, put_string(g_scratch + 0x900, name), 0u, type, out, size) != 0) return 0xDEADu;
    return rd(out);
}

static void setup(void) {
    const uint32_t out = g_scratch + 0x400;
    uint32_t wc[10] = { 8, FAKE_WNDPROC, 0, 0, 0x00400000u, 0, 0, 0, 0, 0 };
    const char* tmp = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    snprintf(s_user, sizeof s_user, "%s/jpt_display_%d", tmp, (int)getpid());
    CHECK(jpt_make_dirs(s_user), "the test folder is made");
    hle_advapi32_init(s_user, "C:\\", "D:\\");
    CHECK(api("advapi32.dll", "RegCreateKeyA", 3, 0x80000002u, put_string(g_scratch + 0x500, "Software\\DreamWorks Interactive\\Trespasser"), out) == 0,
          "the game's key opens");
    s_key = rd(out);
    wc[9] = put_string(g_scratch, "DisplayTest");
    gp_copy_out(g_scratch + 0x40, wc, sizeof wc);
    U32(RegisterClassA, 1, g_scratch + 0x40);
    s_hwnd = U32(CreateWindowExA, 12, 0u, g_scratch, put_string(g_scratch + 0x100, "d"), 0x90080000u, 0u, 0u, 640u, 480u, 0u, 0u, 0x00400000u, 0u);
    CHECK(DDC(DirectDrawCreate, 3, 0u, g_scratch + 0x1000, 0u) == 0, "DirectDrawCreate");
    s_dd = rd(g_scratch + 0x1000);
    CHECK(com(s_dd, DD_SETCOOP, 3, s_hwnd, 0x11u) == 0, "exclusive full-screen cooperative level");
}

static void configure(int aspect, int wide) {
    jpt_config_t cfg;
    jpt_config_defaults(&cfg);
    cfg.aspect = aspect;
    lx_display_configure(&cfg, wide);
}

/* The game reads its screen size from the registry, and reads it as the aspect ratio's gameplay screen, never as a stored value. */
static void test_registry_width_height(void) {
    uint32_t value = 0;
    CHECK(!lx_display_registry_value("Width", &value), "nothing is answered before the display is configured");
    gp_write_u32(g_scratch + 0xA40, 320u);
    api("advapi32.dll", "RegSetValueExA", 6, s_key, put_string(g_scratch + 0xA00, "Width"), 0u, 4u, g_scratch + 0xA40, 4u);
    CHECK(query_dword("Width") == 320u, "a stored width is read back while no display is configured (%u)", query_dword("Width"));
    for (int aspect = 0; aspect < JPT_ASPECT_COUNT; aspect++) {
        configure(aspect, 1);
        CHECK(query_dword("Width") == (uint32_t)jpt_aspects[aspect].compat_w && query_dword("Height") == (uint32_t)jpt_aspects[aspect].compat_h,
              "%s: Width/Height are the gameplay screen (%u x %u)", jpt_aspects[aspect].key, query_dword("Width"), query_dword("Height"));
    }
    configure(JPT_ASPECT_16_9, 0);
    CHECK(query_dword("Width") == 800u && query_dword("Height") == 600u, "without the widescreen hooks the game plays at 4:3 (%u x %u)", query_dword("Width"),
          query_dword("Height"));
}

static unsigned enumerate(void) {
    g_fake_enum_count = 0;
    CHECK(com(s_dd, DD_ENUMMODES, 5, 0u, 0u, 0u, FAKE_ENUMCB) == 0, "EnumDisplayModes");
    return g_fake_enum_count;
}

static int enumerated(unsigned width) {
    for (unsigned i = 0; i < g_fake_enum_count && i < 64; i++)
        if (g_fake_enum_first_dword[i] == width) return 1;
    return 0;
}

/* The game's options list holds 20 entries and does not check: DirectDraw never lists more, and the gameplay screen is one of them. */
static void test_ddraw_modes_and_set_mode(void) {
    for (int aspect = 0; aspect < JPT_ASPECT_COUNT; aspect++) {
        const uint32_t w = (uint32_t)jpt_aspects[aspect].compat_w, h = (uint32_t)jpt_aspects[aspect].compat_h;
        unsigned count;
        configure(aspect, 1);
        count = enumerate();
        CHECK(count > 0 && count <= MODE_LIMIT, "%s: %u modes fit the game's table of %u", jpt_aspects[aspect].key, count, MODE_LIMIT);
        CHECK(enumerated(w), "%s: the gameplay width %u is listed", jpt_aspects[aspect].key, w);
        CHECK(com(s_dd, DD_SETMODE, 4, w, h, 16u) == 0, "%s: SetDisplayMode accepts the gameplay screen %ux%u", jpt_aspects[aspect].key, w, h);
        CHECK(com(s_dd, DD_SETMODE, 4, 3840u, 2160u, 16u) == DDERR_INVALIDMODE, "%s: a 3840x2160 guest screen is refused", jpt_aspects[aspect].key);
        CHECK(com(s_dd, DD_SETMODE, 4, 641u, 480u, 16u) == DDERR_INVALIDMODE, "%s: an unlisted size is refused", jpt_aspects[aspect].key);
        CHECK(com(s_dd, DD_SETMODE, 4, 640u, 480u, 16u) == 0, "%s: 640x480 (the frontend) stays available", jpt_aspects[aspect].key);
    }
}

static int s_monitor_w, s_monitor_h;

static int monitor_size(lx_window_backend_t* b, int setting, int* width, int* height) {
    (void)b;
    (void)setting;
    *width = s_monitor_w, *height = s_monitor_h;
    return 1;
}

/* With Direct3D the game plays at the monitor's own size under the Native preset, as on x86. */
static void test_native_gameplay_screen(void) {
    static const int sizes[][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
    lx_window_backend_t backend = *lx_virtual_backend();
    backend.monitor_size = monitor_size;
    lx_window_set_backend(&backend);
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        jpt_config_t cfg;
        jpt_size_t got;
        s_monitor_w = sizes[i][0], s_monitor_h = sizes[i][1];
        jpt_config_defaults(&cfg);
        cfg.render_preset = JPT_RENDER_NATIVE;
        cfg.aspect = JPT_ASPECT_16_9;
        lx_display_configure(&cfg, 1);
        got = lx_display_hardware_mode();
        CHECK(got.width == s_monitor_w && got.height == s_monitor_h, "%dx%d: the Direct3D gameplay screen (%dx%d)", s_monitor_w,
              s_monitor_h, got.width, got.height);
        CHECK(lx_display_gameplay_mode().width == jpt_aspects[JPT_ASPECT_16_9].compat_w, "%dx%d: Software keeps the compatible screen",
              s_monitor_w, s_monitor_h);
        CHECK(lx_display_mode_listed(s_monitor_w, s_monitor_h) &&
                  com(s_dd, DD_SETMODE, 4, (uint32_t)s_monitor_w, (uint32_t)s_monitor_h, 16u) == 0,
              "%dx%d: DirectDraw offers and sets it", s_monitor_w, s_monitor_h);
    }
    lx_window_set_backend(NULL);
}

/* F11's choice is the next start's window mode, and nothing else in the player's file changes. */
static void test_fullscreen_choice_is_saved(void) {
    char path[1100];
    jpt_config_t cfg;
    FILE* f;
    snprintf(path, sizeof path, "%s/trespasser.ini", s_user);
    f = fopen(path, "wb");
    CHECK(f != NULL, "the settings file is written");
    if (!f) return;
    fputs("aspect_ratio = 21:9\ndisplay_mode = windowed\n", f);
    fclose(f);
    for (int fullscreen = 1; fullscreen >= 0; fullscreen--) {
        lx_settings_save_display_mode(path, fullscreen);
        jpt_config_defaults(&cfg);
        cfg.borderless = !fullscreen;
        CHECK(jpt_config_load(path, &cfg) && cfg.borderless == fullscreen && cfg.aspect == JPT_ASPECT_21_9, "display_mode %d is read back (%d, aspect %d)",
              fullscreen, cfg.borderless, cfg.aspect);
    }
}

static void test_initial_window(void) {
    static const struct {
        jpt_size_t content;
        unsigned dpi;
        int work_w, work_h, w, h;
    } k[] = {
        { { 640, 480 }, 96, 1920, 1040, 640, 480 },
        { { 640, 480 }, 144, 1920, 1040, 960, 720 },
        { { 640, 480 }, 240, 1920, 1040, 1335, 1001 },
        { { 3840, 2160 }, 96, 1920, 1040, 1780, 1001 },
        { { 640, 480 }, 144, 0, 0, 960, 720 },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        const jpt_size_t got = lx_display_initial_client(k[i].content, k[i].dpi, 16, 39, k[i].work_w, k[i].work_h);
        CHECK(got.width == k[i].w && got.height == k[i].h, "initial window %zu: %dx%d, expected %dx%d", i, got.width, got.height, k[i].w,
              k[i].h);
    }
}

int main(void) {
    test_initial_window();
    if (!harness_start()) return 2;
    setup();
    test_registry_width_height();
    test_ddraw_modes_and_set_mode();
    test_native_gameplay_screen();
    test_fullscreen_choice_is_saved();
    lx_display_reset();
    harness_stop();
    CHECK(temp_tree_remove(s_user), "the test folder is removed");
    printf("linux_display_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
