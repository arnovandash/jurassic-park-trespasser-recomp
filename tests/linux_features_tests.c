/* The host features that change the lifted game, on the real guest: the program boots the installed game against the virtual
 * window with its features on (the overrides and lift hooks of src/host over lift116's stable entries), plays New Game into the
 * first level, and reads what the features did to the game's own memory: the overrides installed, the camera's field of view,
 * the official Patch 1.1 level fixes served through the LZ calls, the physics hooks that ran, Maximum object detail, the saved
 * cheats applied to the player, the Ctrl+F12 geometry diagnostic (key table, mesh override and capture of a static object, with a
 * recorder as the hardware renderer) and the Skip Intro answer to the opening. Needs the installed game; otherwise DATA UNAVAILABLE. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "debug_menu.h"
#include "debug_menu_panel.h"
#include "guest_abi.h"
#include "guest_features.h"
#include "jpt_custom_level.h"
#include "jpt_geometry_bridge.h"
#include "linux_d3d.h"
#include "jpt_level_session.h"
#include "linux_hostkeys.h"
#include "guest_memory.h"
#include "linux_boot.h"
#include "linux_guest_ui.h"
#include "linux_hle.h"
#include "linux_log.h"
#include "linux_overrides.h"
#include "linux_panel.h"
#include "linux_window.h"
#include "perf_sections.h"
#include "recomp_types.h"

static int g_checks, g_failures;

#define RECORDER_TEXTURES 4096u
static uint64_t g_recorder_textures;
static unsigned g_recorder_draws;
static int rec_yes(void) { return 1; }
static int rec_begin(uint32_t w, uint32_t h) { (void)w, (void)h; return 1; }
static void rec_size(uint32_t* w, uint32_t* h) { *w = 1280u, *h = 960u; }
static uint64_t rec_create(const jpt_render_tex_desc_t* d, const void* p) { (void)d, (void)p; return ++g_recorder_textures; }
static int rec_update(uint64_t id, const jpt_render_tex_desc_t* d, const void* p, const jpt_render_rect_t* r) { (void)id, (void)d, (void)p, (void)r; return 1; }
static int rec_alive(uint64_t id) { return id != 0 && id <= g_recorder_textures; }
static void rec_destroy(uint64_t id) { (void)id; }
static void rec_scissor(int on, int32_t x, int32_t y, uint32_t w, uint32_t h) { (void)on, (void)x, (void)y, (void)w, (void)h; }
static int rec_draw(const jpt_render_state_t* s, int prim, const jpt_render_vertex_t* v, uint32_t n, const uint16_t* ix, uint32_t ixn) {
    (void)s, (void)prim, (void)v, (void)n, (void)ix, (void)ixn;
    ++g_recorder_draws;
    return 1;
}
static void rec_clear(int c, uint32_t a, int d, float z) { (void)c, (void)a, (void)d, (void)z; }
static void rec_select(uint32_t slot) { (void)slot; }
static void rec_water(float a, float b, const float c[4], const float* w, uint32_t x, uint32_t y) { (void)a, (void)b, (void)c, (void)w, (void)x, (void)y; }
static void rec_sky(const float s[5]) { (void)s; }
static void rec_ao(int l, float t, int g) { (void)l, (void)t, (void)g; }
static int rec_read(const jpt_render_rect_t* b, uint32_t w, uint32_t h, uint16_t* out, size_t pitch) {
    (void)w, (void)h;
    for (uint32_t y = 0; y < b->h; y++) memset(out + y * pitch, 0, (size_t)b->w * 2u);
    return 1;
}
static int rec_read_last(uint16_t* out, uint32_t w, uint32_t h, size_t pitch) {
    for (uint32_t y = 0; y < h; y++) memset(out + y * pitch, 0, (size_t)w * 2u);
    return 1;
}
static int rec_overlay(const uint32_t* b, size_t pitch, const jpt_render_rect_t* box, uint32_t w, uint32_t h, int opaque) { (void)b, (void)pitch, (void)box, (void)w, (void)h, (void)opaque; return 1; }
static unsigned rec_generation(void) { return 1; }
static const lx_gpu_ops_t k_recorder = { "Recorder", rec_yes, rec_begin, rec_size, rec_yes, rec_create, rec_update, rec_alive, rec_destroy, rec_scissor, rec_draw,
                                         rec_clear, rec_select, rec_water, rec_sky, rec_ao, rec_read, rec_read_last, rec_overlay, rec_generation,
                                         NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };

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

#define LOG_FILE "build/linux_features_tests.log"
#define SETTINGS_FILE "build/linux_features_tests.ini"
#define MENU_FRAMES 300
#define LEVEL_FRAMES 900
#define NEW_GAME_X 310
#define NEW_GAME_Y 105

static const uint32_t k_shared[] = {
    0x0040DA00, 0x00410540, 0x004610D0, 0x00419330, 0x004195A0, 0x00419800, 0x004199D0, 0x00419C60, 0x00419CE0, 0x00419DB0, 0x00419E30,
    0x0041A200, 0x0041ADF0, 0x0041AE50, 0x0041AF00, 0x004213F0, 0x004218C0, 0x00475F60, 0x0049E530, 0x004EDFA0, 0x004F0960, 0x004F3FB0, 0x005194F0, 0x0051FD90,
    0x0060FC10, 0x005F80B0, 0x005F8A20, 0x005F8B10, 0x005FA530, 0x005FA870, 0x00614F50,
};

static void queue_mouse(lx_event_kind_t kind, int down) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind, ev.x = NEW_GAME_X, ev.y = NEW_GAME_Y, ev.vk = 1, ev.down = down;
    lx_virtual_queue_event(&ev);
}

static unsigned s_pairs;

static void count_pairs(void) {
    physics_counts_t pc;
    physics_counts_take(&pc);
    s_pairs += pc.pairs;
}

static char* read_log(void) {
    FILE* f = fopen(LOG_FILE, "rb");
    char* text;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = (char*)calloc((size_t)n + 1, 1);
    if (text && fread(text, 1, (size_t)n, f) != (size_t)n) text[0] = 0;
    fclose(f);
    return text;
}

static uint32_t read32(uint32_t va) {
    const uint32_t* p = (const uint32_t*)gm_ptr_checked(va, 4, 0);
    return p ? *p : 0;
}

typedef struct {
    unsigned frames;
    unsigned shared_installed, shared_total;
    uint32_t world, player, player_flags, detail;
    int cheats_open, cheats_hits, cheats_rows, cheats_has_invulnerable, objectives_open, objectives_goals;
    unsigned long long terrain_calls, human_idof;
    int evaluated;
    jpt_geometry_stats_t geometry;
    int geometry_enabled, geometry_packet, geometry_projected, geometry_disabled;
    unsigned geometry_triangles;
    char geometry_status[400];
    int console_ammo_before, console_ammo_after, console_shown, console_input_open, console_input_closed, console_closed,
        console_white_empty, console_white_typed, console_white_closed, console_dark_empty, console_dark_closed;
    char console_text[4][16];
    int pixels; /* this run presents the CPU picture (the software renderer): the edit box's pixels can be read from it */
    int bones_off_red, bones_on_red, bones_flag;
} state_t;

#define WORLD_VA 0x0073F444u
#define PLAYER_VA 0x0066EF64u
#define PLAYER_FLAGS 0xDCu
#define RENDER_SETTINGS_VA 0x006D2224u
#define DETAIL_REDUCE 0x33u

static void queue_key(uint32_t vk) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = LX_EV_KEY, ev.vk = vk, ev.down = 1;
    lx_virtual_queue_event(&ev);
    ev.down = 0;
    lx_virtual_queue_event(&ev);
}

static void queue_key_state(uint32_t vk, int down) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = LX_EV_KEY, ev.vk = vk, ev.down = down;
    lx_virtual_queue_event(&ev);
}

static void queue_char(uint32_t c) {
    lx_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = LX_EV_CHAR, ev.vk = c;
    lx_virtual_queue_event(&ev);
}

static void queue_typed(uint32_t vk) {
    queue_key_state(vk, 1);
    queue_char(vk);
    queue_key_state(vk, 0);
}

static void ctrl_f11(uint32_t ctrl) {
    const lx_event_t repeat = { .kind = LX_EV_KEY, .vk = 0x7A, .down = 1, .repeat = 1 };
    queue_key_state(ctrl, 1);
    queue_key_state(0x7A, 1);
    lx_virtual_queue_event(&repeat);
    queue_key_state(ctrl, 0);
    queue_key_state(0x7A, 0);
}

#define GAMEWND_CONSOLE 0x38u
#define EDIT_TEXT 0x24u
#define AMMO_FLAGS_VA 0x0066ECC1u
#define INPUT_OBJECT_VA 0x0073DC88u
#define INPUT_ENABLED 0x80u

static uint32_t console_control(void) {
    guest_ui_view_t v;
    return lx_guest_ui_probe(&v) && v.kind == GUEST_WND_GAME ? read32(v.top + GAMEWND_CONSOLE) : 0;
}

static int read_byte(uint32_t va) {
    const uint8_t* p = (const uint8_t*)gm_ptr_checked(va, 1, 0);
    return p ? *p : -1;
}

static int game_input_enabled(void) {
    const uint32_t object = read32(INPUT_OBJECT_VA);
    return object ? read_byte(object + INPUT_ENABLED) : -1;
}

static void read_console_text(state_t* s, int slot) {
    const uint32_t control = console_control(), text = control ? read32(control + EDIT_TEXT) : 0;
    const char* typed = text ? (const char*)gm_ptr_checked(text, 1, 0) : NULL;
    snprintf(s->console_text[slot], sizeof s->console_text[slot], "%.*s", 15, typed ? typed : "?");
}

/* The pixels of the game's own edit box in the last presented frame: bright ones in its rectangle along the bottom left. */
static int console_white_pixels(const char* path) {
    FILE* f;
    int w = 0, h = 0, max = 0, count = 0;
    unsigned char* rgb;
    if (!lx_virtual_dump_ppm(path) || !(f = fopen(path, "rb"))) return -1;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &max) != 3 || fgetc(f) == EOF || w < 64 || h < 64 || (rgb = (unsigned char*)malloc((size_t)w * (size_t)h * 3u)) == NULL) {
        fclose(f);
        return -1;
    }
    if (fread(rgb, 3, (size_t)w * (size_t)h, f) == (size_t)w * (size_t)h)
        for (int y = h - 20; y < h; y++)
            for (int x = 0; x < 300 && x < w; x++) {
                const unsigned char* p = rgb + ((size_t)y * (size_t)w + (size_t)x) * 3u;
                count += p[0] > 200 && p[1] > 200 && p[2] > 200;
            }
    else
        count = -1;
    free(rgb);
    fclose(f);
    lx_log("test", "console pixels: %d bright in the edit box's rectangle of %s", count, path);
    return count;
}

/* White and near-black pixels of a rectangle of the last presented frame (a negative y counts from the bottom). */
static int region_counts(const char* path, int x0, int y0, int x1, int y1, int* white, int* dark) {
    FILE* f;
    int w = 0, h = 0, max = 0, ok = 0;
    unsigned char* rgb;
    *white = *dark = 0;
    if (!lx_virtual_dump_ppm(path) || !(f = fopen(path, "rb"))) return 0;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &max) != 3 || fgetc(f) == EOF || w < 64 || h < 64 || (rgb = (unsigned char*)malloc((size_t)w * (size_t)h * 3u)) == NULL) {
        fclose(f);
        return 0;
    }
    if (fread(rgb, 3, (size_t)w * (size_t)h, f) == (size_t)w * (size_t)h) {
        ok = 1;
        if (y0 < 0) y0 += h;
        if (y1 <= 0) y1 += h;
        for (int y = y0; y < y1 && y < h; y++)
            for (int x = x0; x < x1 && x < w; x++) {
                const unsigned char* p = rgb + ((size_t)y * (size_t)w + (size_t)x) * 3u;
                *white += p[0] > 200 && p[1] > 200 && p[2] > 200;
                *dark += p[0] < 24 && p[1] < 24 && p[2] < 24;
            }
    }
    free(rgb);
    fclose(f);
    return ok;
}

static void console_steps(unsigned frame, state_t* s) {
    const unsigned e = s->frames;
    if (frame == e - 520) s->console_ammo_before = read_byte(AMMO_FLAGS_VA);
    if (frame == e - 520) ctrl_f11(0xA2);
    if (frame == e - 500) {
        s->console_shown = console_control() != 0 && (read32(console_control() + 8u) & 4u) != 0;
        s->console_input_open = game_input_enabled();
        if (s->pixels) {
            int white;
            s->console_white_empty = console_white_pixels("build/linux_features_console_empty.ppm");
            region_counts("build/linux_features_console_empty.ppm", 0, -20, 300, 0, &white, &s->console_dark_empty);
        }
        read_console_text(s, 0);
    }
    if (frame == e - 497) {
        queue_typed('W');
        queue_typed('O');
        queue_typed('X');
    }
    if (frame == e - 490) read_console_text(s, 1);
    if (frame == e - 489) queue_key_state(0x08, 1), queue_key_state(0x08, 0);
    if (frame == e - 482) read_console_text(s, 2);
    if (frame == e - 481) queue_typed('O');
    if (frame == e - 474) {
        read_console_text(s, 3);
        if (s->pixels) s->console_white_typed = console_white_pixels("build/linux_features_console_typed.ppm");
    }
    if (frame == e - 470) queue_typed(0x0D);
    if (frame == e - 450) s->console_ammo_after = read_byte(AMMO_FLAGS_VA);
    if (frame == e - 440) ctrl_f11(0xA3);
    if (frame == e - 420) {
        s->console_closed = console_control() != 0 && (read32(console_control() + 8u) & 4u) == 0;
        s->console_input_closed = game_input_enabled();
        if (s->pixels) {
            int white;
            s->console_white_closed = console_white_pixels("build/linux_features_console_closed.ppm");
            region_counts("build/linux_features_console_closed.ppm", 0, -20, 300, 0, &white, &s->console_dark_closed);
        }
    }
}

/* The game's console commands on the running Beach, each typed into the open console and run with Enter; the game's own state is
 * read after each one. 1.0's ExecuteCheat runs every command; the host's entries restored INVUL and TELE and guard the others. */
#define CMD_FRAMES 80u
#define CMD_FIRST (MENU_FRAMES + 400u)
#define VT_KEYS 16
#define LONG_WORD "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"

static const char* const k_commands[] = {
    "INVUL", "INVUL", "TNEXT", "TNEXT", "TELE -1700, -700, 60", "TELE", "TELE 1, 2", "GORE 0", "GORE", "GORE 7",
    "IMOUSE 1", "IMOUSE", "IMOUSE 0", "SORT BTF", "SORT", ("SORT " LONG_WORD), "SORT FTB", "BIONICWOMAN", "BIONICWOMAN",
    "DINOS", "DINOS", "LOC", "LOC", "BONES", "BONES", "WOO", "FOO", "WIN",
};
#define COMMANDS (sizeof k_commands / sizeof k_commands[0])

typedef struct {
    int invulnerable, gore, imouse, sort, boring, loc, bones, ammo, won, playing;
    float x, y, speed;
    char typed[80];
} game_state_t;

typedef struct {
    unsigned frames;
    int shown;
    game_state_t before, after[COMMANDS];
    float typed_x[COMMANDS], typed_y[COMMANDS]; /* where Anne was just before each Enter */
} commands_state_t;

#define GORE_VA 0x0066BB3Cu
#define INVERT_MOUSE_VA 0x006603D8u
#define STEP_MULTIPLIER_VA 0x0066B6FCu
#define AI_SYSTEM_VA 0x0066E77Cu
#define LOCATION_VA 0x0066DE50u
#define PHYSICS_SYSTEM_VA 0x0067A000u
#define SHOW_BONES 0x52u
#define SORT_METHOD 0x48u
#define GAME_OVER 0x50u
#define PRESENCE_POS 0x30u

static float read_float(uint32_t va) {
    const float* p = (const float*)gm_ptr_checked(va, 4, 0);
    return p ? *p : -1.0f;
}

static void read_game(game_state_t* g) {
    const uint32_t player = read32(PLAYER_VA), renderer = read32(RENDER_SETTINGS_VA), settings = renderer ? read32(renderer) : 0;
    const uint32_t ai = read32(AI_SYSTEM_VA), physics = read32(PHYSICS_SYSTEM_VA), world = read32(WORLD_VA);
    const uint32_t control = console_control(), text = control ? read32(control + EDIT_TEXT) : 0;
    const char* typed = text ? (const char*)gm_ptr_checked(text, 1, 0) : NULL;
    g->invulnerable = player ? (int)((read32(player + PLAYER_FLAGS) >> 8) & 0xFFu) : -1;
    g->x = player ? read_float(player + PRESENCE_POS) : 0.0f;
    g->y = player ? read_float(player + PRESENCE_POS + 4u) : 0.0f;
    g->gore = (int)read32(GORE_VA);
    g->imouse = read_byte(INVERT_MOUSE_VA);
    g->sort = settings ? (int)read32(settings + SORT_METHOD) : -1;
    g->speed = read_float(STEP_MULTIPLIER_VA);
    g->boring = ai ? (int)((read32(ai + 0x50u) >> 16) & 0xFFu) : -1;
    g->loc = read_byte(LOCATION_VA);
    g->bones = physics ? read_byte(physics + SHOW_BONES) : -1;
    g->ammo = read_byte(AMMO_FLAGS_VA);
    g->won = world ? read_byte(world + GAME_OVER) : -1;
    {
        guest_ui_view_t v;
        g->playing = lx_guest_ui_probe(&v) && v.kind == GUEST_WND_GAME && read_byte(v.top + 8u) == 0;
    }
    snprintf(g->typed, sizeof g->typed, "%s", typed ? typed : "");
}

static uint32_t key_of(char c) {
    if (c >= 'a' && c <= 'z') return (uint32_t)(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ') return (uint32_t)c;
    return c == ',' ? 0xBCu : c == '-' ? 0xBDu : 0xBEu;
}

static void type_char(char c) {
    queue_key_state(key_of(c), 1);
    queue_char((uint32_t)(unsigned char)c);
    queue_key_state(key_of(c), 0);
}

static void click_new_game(unsigned frame, unsigned first);

static void commands_hook(unsigned frame, void* user) {
    commands_state_t* s = (commands_state_t*)user;
    if (frame == s->frames) count_pairs();
    click_new_game(frame, MENU_FRAMES);
    if (frame == CMD_FIRST - 40u) ctrl_f11(0xA3);
    if (frame == CMD_FIRST - 2u) {
        s->shown = console_control() != 0 && (read32(console_control() + 8u) & 4u) != 0;
        read_game(&s->before);
    }
    if (frame < CMD_FIRST || frame >= CMD_FIRST + CMD_FRAMES * COMMANDS) return;
    {
        const unsigned i = (frame - CMD_FIRST) / CMD_FRAMES, at = (frame - CMD_FIRST) % CMD_FRAMES;
        const size_t n = strlen(k_commands[i]);
        if (at < 4u)
            for (int k = 0; k < VT_KEYS; k++) queue_key_state(0x08, 1), queue_key_state(0x08, 0);
        if (at >= 6u && at - 6u < n) type_char(k_commands[i][at - 6u]);
        if (at == 71u) read_game(&s->after[i]), s->typed_x[i] = s->after[i].x, s->typed_y[i] = s->after[i].y;
        if (at == 72u) queue_typed(0x0D);
        if (at == 78u) {
            char typed[80];
            memcpy(typed, s->after[i].typed, sizeof typed);
            read_game(&s->after[i]);
            memcpy(s->after[i].typed, typed, sizeof typed);
        }
    }
}

static int close_to(float a, float b, float tolerance) { return a - b < tolerance && b - a < tolerance; }

/* Every field but the position and what the command changes is the same as before it. */
static int others_kept(const game_state_t* a, const game_state_t* b) {
    return a->invulnerable == b->invulnerable && a->gore == b->gore && a->imouse == b->imouse && a->sort == b->sort && a->speed == b->speed &&
           a->boring == b->boring && a->loc == b->loc && a->bones == b->bones && a->ammo == b->ammo && a->won == b->won;
}

static void check_commands(const commands_state_t* s) {
    const game_state_t* a = s->after;
    const game_state_t* b = &s->before;
    CHECK(s->shown && b->invulnerable == 1 && b->ammo == 1, "the console is open over the Beach, with the saved Invulnerability and Infinite Ammo (%d, %d, %d)",
          s->shown, b->invulnerable, b->ammo);
    for (unsigned i = 0; i < COMMANDS; i++)
        CHECK(!strcmp(a[i].typed, k_commands[i]) || (i == 15 && !strncmp(a[i].typed, "SORT AAAA", 9)), "\"%s\" was typed whole (\"%s\")",
              k_commands[i], a[i].typed);
    CHECK(a[0].invulnerable == 0 && a[1].invulnerable == 1, "INVUL, compiled out of retail, flips CPlayer::bInvulnerable and back (%d, %d)",
          a[0].invulnerable, a[1].invulnerable);
    CHECK(close_to(a[2].x, -1937.59f, 2.0f) && close_to(a[2].y, -880.62f, 2.0f), "the first TNEXT goes to the Beach's last teleport object, Teleport00 (%.2f, %.2f)",
          a[2].x, a[2].y);
    CHECK(close_to(a[3].x, -1666.45f, 2.0f) && close_to(a[3].y, -720.41f, 2.0f), "the next TNEXT to Teleport01, in the game's list order (%.2f, %.2f)", a[3].x, a[3].y);
    CHECK(close_to(a[4].x, -1700.0f, 1.0f) && close_to(a[4].y, -700.0f, 1.0f), "TELE x, y, z, compiled out of retail, moves Anne there (%.2f, %.2f)", a[4].x, a[4].y);
    /* Each refused TELE is measured across its own Enter: Anne keeps settling between commands after the first TELE dropped her. */
    CHECK(close_to(a[5].x, s->typed_x[5], 0.5f) && close_to(a[5].y, s->typed_y[5], 0.5f) && close_to(a[6].x, s->typed_x[6], 0.5f) &&
              close_to(a[6].y, s->typed_y[6], 0.5f) && others_kept(&a[5], &a[4]) && others_kept(&a[6], &a[4]),
          "TELE without a position or with two values moves nothing and does not crash (%.2f,%.2f -> %.2f,%.2f / %.2f,%.2f -> %.2f,%.2f)", s->typed_x[5],
          s->typed_y[5], a[5].x, a[5].y, s->typed_x[6], s->typed_y[6], a[6].x, a[6].y);
    CHECK(a[7].gore == 0 && a[8].gore == 2 && a[9].gore == 2, "GORE 0, GORE alone (1.1's rule, a crash in 1.0) and GORE 7 clamped (%d, %d, %d)",
          a[7].gore, a[8].gore, a[9].gore);
    CHECK(a[10].imouse == 1 && a[11].imouse == 1 && a[12].imouse == 0, "IMOUSE 1, IMOUSE alone ignored (a crash in 1.0), IMOUSE 0 (%d, %d, %d)",
          a[10].imouse, a[11].imouse, a[12].imouse);
    CHECK(a[13].sort == 2 && a[14].sort == 2 && a[15].sort == 2 && a[16].sort == 1,
          "SORT BTF and FTB set the renderer's presort; SORT alone and an overlong word change nothing (%d, %d, %d, %d)", a[13].sort, a[14].sort,
          a[15].sort, a[16].sort);
    CHECK(close_to(a[17].speed, 0.3f, 0.0001f) && a[18].speed == 1.0f, "BIONICWOMAN slows the game step to 0.3 and back (%.3f, %.3f)", a[17].speed, a[18].speed);
    CHECK(a[19].boring == !b->boring && a[20].boring == b->boring, "DINOS flips the AI system's bBoring and back (%d, %d)", a[19].boring, a[20].boring);
    CHECK(a[21].loc == !b->loc && a[22].loc == b->loc, "LOC flips the location display and back (%d, %d)", a[21].loc, a[22].loc);
    CHECK(a[23].bones == !b->bones && a[24].bones == b->bones, "BONES flips the physics system's bShowBones and back (%d, %d)", a[23].bones, a[24].bones);
    CHECK(a[25].ammo == 0, "WOO flips g_bUnlimitedAmmo off (%d)", a[25].ammo);
    CHECK(others_kept(&a[26], &a[25]), "an unknown command changes nothing");
    CHECK(a[26].playing == 1 && a[26].won == 0 && a[27].playing == 0 && a[27].won == 0,
          "WIN ends the game: CGameWnd takes CWorld's game-over flag on its next frame and ends (playing %d, then %d)", a[26].playing, a[27].playing);
}

static void look_at_menu(state_t* s, int cheats) {
    dmp_frame_t f;
    memset(&f, 0, sizeof f);
    debug_menu_fill_frame(&f);
    if (cheats) {
        s->cheats_open = debug_menu_open_menu();
        s->cheats_hits = lx_panel_hits() && lx_panel_hits()->valid;
        s->cheats_rows = f.row_count;
        for (int i = 0; i < f.row_count; i++) s->cheats_has_invulnerable |= strstr(f.rows[i].text, "Invulnerab") != NULL;
    } else {
        s->objectives_open = debug_menu_open_menu();
        for (int i = 0; i < f.row_count; i++) s->objectives_goals += f.rows[i].kind == DM_ROW_GOAL;
    }
}

static void look_at_geometry(state_t* s) {
    float clip[4][4];
    const jpt_geometry_packet_t* p;
    s->geometry = *jpt_geometry_stats();
    jpt_geometry_status(s->geometry_status, sizeof s->geometry_status, "test");
    p = jpt_geometry_consume(jpt_session_world_generation(), 1);
    s->geometry_packet = p != NULL;
    if (!p) return;
    s->geometry_triangles = p->triangle_count;
    if (jpt_geometry_clip_matrix(p, 1280.0f, 960.0f, clip))
        for (unsigned i = 0; i < p->point_count; i++) {
            const float* v = p->points[i];
            float w = clip[3][0] * v[0] + clip[3][1] * v[1] + clip[3][2] * v[2] + clip[3][3];
            float x = clip[0][0] * v[0] + clip[0][1] * v[1] + clip[0][2] * v[2] + clip[0][3];
            s->geometry_projected |= w > 0.0f && x / w > -4.0f && x / w < 4.0f;
        }
    lx_hostkeys_filter(0x100, 0x7B, 0, 0, 1, 0);
    s->geometry_disabled = !jpt_geometry_enabled();
}

static void hook(unsigned frame, void* user) {
    state_t* s = (state_t*)user;
    console_steps(frame, s);
    if (frame == s->frames - 60) queue_key(0x79);
    if (frame == s->frames - 30) {
        look_at_menu(s, 1);
        queue_key(0x1B);
        queue_key(0x72);
    }
    if (frame == s->frames) look_at_menu(s, 0);
    if (frame == s->frames - 200) {
        lx_hostkeys_filter(0x100, 0x7B, 0, 0, 1, 0);
        s->geometry_enabled = jpt_geometry_enabled();
    }
    if (frame == s->frames - 100) look_at_geometry(s);
    if (frame == MENU_FRAMES) queue_mouse(LX_EV_MOUSE_MOVE, 0);
    if (frame == MENU_FRAMES + 2) queue_mouse(LX_EV_MOUSE_BUTTON, 1);
    if (frame == MENU_FRAMES + 4) queue_mouse(LX_EV_MOUSE_BUTTON, 0);
    if (frame != s->frames) return;
    s->evaluated = 1;
    for (unsigned i = 0; i < sizeof k_shared / sizeof k_shared[0]; i++) {
        s->shared_total++;
        s->shared_installed += lx_overrides_state(k_shared[i]) == OVERRIDE_INSTALLED;
    }
    count_pairs();
    s->terrain_calls = perf_section_calls(PS_TERRAIN_UPDATE);
    s->human_idof = perf_section_calls(PS_PHYSICS_HUMAN_IDOF);
    active_ai_summary();
    s->world = read32(WORLD_VA);
    s->player = read32(PLAYER_VA);
    s->player_flags = s->player ? read32(s->player + PLAYER_FLAGS) : 0;
    {
        uint32_t renderer = read32(RENDER_SETTINGS_VA), settings = renderer ? read32(renderer) : 0;
        const uint8_t* b = settings ? (const uint8_t*)gm_ptr_checked(settings + DETAIL_REDUCE, 1, 0) : NULL;
        s->detail = b ? *b : 0xFFFFu;
    }
}

#define VT_DIRECT_LOAD_116 0x00646888u
#define VT_MAIN_WND_116 0x006466B8u

typedef struct {
    unsigned frames;
    uint32_t front_before, front_open, front_closed;
    unsigned depth_open, depth_closed;
} direct_load_state_t;

/* Ctrl+Shift+Q+W in the main menu: the game's own handler opens Direct Load over it, Escape closes it. */
static void direct_load_hook(unsigned frame, void* user) {
    direct_load_state_t* d = (direct_load_state_t*)user;
    guest_ui_view_t v;
    if (frame == MENU_FRAMES + 20 && lx_guest_ui_probe(&v)) d->front_before = v.top_vtable;
    if (frame == MENU_FRAMES + 30) {
        queue_key_state(0x11, 1);
        queue_key_state(0x10, 1);
        queue_key_state(0x51, 1);
    }
    if (frame == MENU_FRAMES + 40) {
        queue_key_state(0x57, 1);
        queue_key_state(0x57, 0);
    }
    if (frame == MENU_FRAMES + 50) {
        queue_key_state(0x51, 0);
        queue_key_state(0x10, 0);
        queue_key_state(0x11, 0);
    }
    if (frame == MENU_FRAMES + 90 && lx_guest_ui_probe(&v)) {
        d->front_open = v.top_vtable;
        d->depth_open = v.depth;
        queue_key(0x1B);
    }
    if (frame == MENU_FRAMES + 130 && lx_guest_ui_probe(&v)) {
        d->front_closed = v.top_vtable;
        d->depth_closed = v.depth;
    }
}

/* Red pixels of the last presented frame: BONES draws the physics boxes in red. */
static int red_pixels(const char* path) {
    FILE* f;
    int w = 0, h = 0, max = 0, count = 0;
    unsigned char* rgb;
    if (!lx_virtual_dump_ppm(path) || !(f = fopen(path, "rb"))) return -1;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &max) != 3 || fgetc(f) == EOF || w < 64 || h < 64 || (rgb = (unsigned char*)malloc((size_t)w * (size_t)h * 3u)) == NULL) {
        fclose(f);
        return -1;
    }
    if (fread(rgb, 3, (size_t)w * (size_t)h, f) == (size_t)w * (size_t)h)
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++) count += rgb[i * 3] > 200 && rgb[i * 3 + 1] < 60 && rgb[i * 3 + 2] < 60;
    else
        count = -1;
    free(rgb);
    fclose(f);
    return count;
}

/* After the WOO run: BONES typed into the console, then the frame is read with the console closed. */
static void bones_steps(unsigned frame, state_t* s) {
    const unsigned e = s->frames;
    if (frame == e - 410) s->bones_off_red = red_pixels("build/linux_features_bones_off.ppm");
    if (frame == e - 400) ctrl_f11(0xA2);
    if (frame >= e - 380 && frame < e - 375) type_char("BONES"[frame - (e - 380)]);
    if (frame == e - 370) queue_typed(0x0D);
    if (frame == e - 360) queue_key_state(0x1B, 1), queue_key_state(0x1B, 0);
    if (frame == e - 300) {
        const uint32_t physics = read32(PHYSICS_SYSTEM_VA);
        s->bones_flag = physics ? read_byte(physics + SHOW_BONES) : -1;
        s->bones_on_red = red_pixels("build/linux_features_bones_on.ppm");
    }
}

static void software_hook(unsigned frame, void* user) {
    if (frame == MENU_FRAMES) queue_mouse(LX_EV_MOUSE_MOVE, 0);
    if (frame == MENU_FRAMES + 2) queue_mouse(LX_EV_MOUSE_BUTTON, 1);
    if (frame == MENU_FRAMES + 4) queue_mouse(LX_EV_MOUSE_BUTTON, 0);
    console_steps(frame, (state_t*)user);
    bones_steps(frame, (state_t*)user);
    if (frame == ((state_t*)user)->frames) count_pairs();
}

#define SYNTH_USER "build/linux_features_tests_user"
#define SYNTH_SCENE "synth.scn"
#define STARTUP_AGAIN_DISMISS 150
#define STARTUP_AGAIN_CLICK 250
#define STARTUP_AGAIN_END 420

typedef struct {
    unsigned frames;
    int again; /* New Game is chosen a second time after the first load ended */
    int menu_front, loaded_before_click;
    uint32_t front_before_dismiss, front_before_again; /* vtable of the window in front, 0 when none was probed */
    size_t log_from; /* this run's first log byte: earlier runs of the suite loaded levels of their own */
    uint32_t world, player;
} startup_state_t;

static int write_text(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    fputs(text, f);
    return fclose(f) == 0;
}

/* A package of one scene made here, under the test's own user folder. The scene's bytes are not a level: the game refuses it when
 * New Game asks for it. The map records the READY verdict the launcher writes after its analysis. newgame is the runtime
 * map's "newgame" line (an fm.ini's StartLevel and NewGameMovie), or NULL for a
 * package without an fm.ini. */
static int make_synthetic_package(const char* package, const char* newgame) {
    char dir[256], file[300], map[256];
    mkdir(SYNTH_USER, 0777);
    mkdir(SYNTH_USER "/custom_levels", 0777);
    snprintf(dir, sizeof dir, "%s/custom_levels/%s", SYNTH_USER, package);
    mkdir(dir, 0777);
    snprintf(file, sizeof file, "%s/" SYNTH_SCENE, dir);
    if (!write_text(file, "synthetic scene")) return 0;
    snprintf(map, sizeof map, "trespasser-runtime 1\nscene " SYNTH_SCENE "\ncompat " SYNTH_SCENE "|ready\nfile data/" SYNTH_SCENE "|" SYNTH_SCENE "\n");
    if (newgame) snprintf(map + strlen(map), sizeof map - strlen(map), "newgame %s\n", newgame);
    snprintf(file, sizeof file, "%s/runtime.map", dir);
    return write_text(file, map);
}

static void click_new_game(unsigned frame, unsigned first) {
    if (frame == first) queue_mouse(LX_EV_MOUSE_MOVE, 0);
    if (frame == first + 2) queue_mouse(LX_EV_MOUSE_BUTTON, 1);
    if (frame == first + 4) queue_mouse(LX_EV_MOUSE_BUTTON, 0);
}

static void startup_hook(unsigned frame, void* user) {
    startup_state_t* s = (startup_state_t*)user;
    guest_ui_view_t v;
    if (frame == MENU_FRAMES - 10) {
        char* log = read_log();
        const char* run = log && strlen(log) >= s->log_from ? log + s->log_from : NULL;
        s->menu_front = lx_guest_ui_probe(&v) && v.kind == GUEST_WND_MAIN_MENU;
        s->loaded_before_click = run && (strstr(run, "New Game of") || strstr(run, "begin reason="));
        free(log);
    }
    if (frame == MENU_FRAMES + STARTUP_AGAIN_DISMISS - 1) s->front_before_dismiss = lx_guest_ui_probe(&v) ? v.top_vtable : 0;
    if (frame == MENU_FRAMES + STARTUP_AGAIN_CLICK - 1) s->front_before_again = lx_guest_ui_probe(&v) ? v.top_vtable : 0;
    click_new_game(frame, MENU_FRAMES);
    /* The refused scene leaves the game's OK message: the first Enter focuses its button, the second presses it. */
    if (s->again && (frame == MENU_FRAMES + STARTUP_AGAIN_DISMISS || frame == MENU_FRAMES + STARTUP_AGAIN_DISMISS + 20)) queue_key(0x0D);
    if (s->again) click_new_game(frame, MENU_FRAMES + STARTUP_AGAIN_CLICK);
    if (frame == s->frames) {
        s->world = read32(WORLD_VA);
        s->player = read32(PLAYER_VA);
    }
}

static int listed_scenes(const char* log) {
    int n = 0;
    const char* at = log ? strstr(log, "scene listing ") : NULL;
    return at && sscanf(strstr(at, ": ") ? strstr(at, ": ") + 2 : "", "%d scene(s)", &n) == 1 ? n : -1;
}

static int occurrences(const char* text, const char* needle) {
    int n = 0;
    for (const char* at = text ? strstr(text, needle) : NULL; at; at = strstr(at + strlen(needle), needle)) n++;
    return n;
}

static size_t log_size(void) {
    char* log = read_log();
    const size_t n = log ? strlen(log) : 0;
    free(log);
    return n;
}

static void write_settings(const char* extra) {
    FILE* f = fopen(SETTINGS_FILE, "wb");
    if (!f) return;
    fprintf(f, "fov = 90\nactive_ai = enhanced\ndual_stow = on\nmax_object_detail = on\nofficial_patch_117 = on\n"
               "cheat_invulnerability = on\ncheat_infinite_ammo = on\n%s", extra ? extra : "");
    fclose(f);
}

int main(int argc, char** argv) {
    const char* env = getenv("TRESPASSER_GAME_DIR");
    lx_boot_options_t o;
    lx_boot_result_t r;
    state_t s;
    char* log;
    size_t log_end = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    memset(&o, 0, sizeof o);
    memset(&s, 0, sizeof s);
    o.game_dir = argc > 1 ? argv[1] : env && *env ? env : "game";
    o.version = "en-116";
    o.user_root = "build/linux_features_tests_user";
    o.settings_file = SETTINGS_FILE;
    o.use_features = 1;
    jpt_geometry_allow(1);
    o.frame_hook = hook;
    o.hook_user = &s;
    s.frames = MENU_FRAMES + LEVEL_FRAMES;
    o.frame_limit = s.frames;
    remove(LOG_FILE);
    lx_log_open(NULL, LOG_FILE);
    write_settings("");
    o.gpu = &k_recorder;

    lx_boot_headless(&o, &r);
    if (r.status == LX_BOOT_DATA_UNAVAILABLE) {
        printf("linux_features_tests: skipped - DATA UNAVAILABLE (no guest image under %s)\n", o.game_dir);
        printf("linux_features_tests: 1 checks, 0 failures\n");
        return 0;
    }
    printf("  New Game with the features on: %s: %s, %u of %u overrides installed, %u lift hooks\n", lx_boot_status_name(r.status), r.detail,
           r.overrides_installed, r.overrides_listed, r.lift_hooks);
    printf("  geometry: %u mesh calls (%u from the scene traversal), %u candidates, %u aimed, skipped %u/%u/%u/%u/%u, %u triangles selected\n",
           s.geometry.hooks, s.geometry.scene_hooks, s.geometry.candidates, s.geometry.offered, s.geometry.rejected[0],
           s.geometry.rejected[1], s.geometry.rejected[2], s.geometry.rejected[3], s.geometry.rejected[4], s.geometry_triangles);
    CHECK(r.status == LX_BOOT_FRAME_PRESENTED && s.evaluated, "the guest plays New Game into the first level with the features on: %s (%s)",
          lx_boot_status_name(r.status), r.detail);
    CHECK(r.overrides_listed == 98 && r.lift_hooks == 46, "lift116 carries 98 override sites and 46 lift hook sites (%u, %u)", r.overrides_listed, r.lift_hooks);
    CHECK(s.shared_installed == s.shared_total && s.shared_total == sizeof k_shared / sizeof k_shared[0],
          "every shared override is installed on the lifted game (%u of %u)", s.shared_installed, s.shared_total);
    CHECK(r.overrides_installed >= s.shared_installed, "the boot reports the installed count (%u)", r.overrides_installed);
    CHECK(s.world != 0 && s.player != 0, "a level is running: the world and Anne exist (%08X, %08X)", s.world, s.player);
    CHECK((s.player_flags & 0x100u) != 0, "the saved Invulnerability cheat reached the game's own CPlayer flags (%08X)", s.player_flags);
    CHECK(s.detail == 0, "World Detail Maximum (from the settings file's Maximum object detail) cleared the renderer's "
          "bDetailReduce (%u)", s.detail);
    CHECK(s.terrain_calls > 0, "CQuadRootTIN::Update ran through the terrain override (%llu calls)", s.terrain_calls);
    CHECK(s.human_idof > 0, "Anne's skeleton steps ran through the Pelvic_IDOF override: the crouch clamps and the hand carrier (%llu steps)", s.human_idof);
    CHECK(s.cheats_open == 1 && s.cheats_hits && s.cheats_rows > 3 && s.cheats_has_invulnerable,
          "F10 opened the Cheats panel over the running level and the frame was drawn with its rows (open %d, hit table %d, %d rows, Invulnerability %d)",
          s.cheats_open, s.cheats_hits, s.cheats_rows, s.cheats_has_invulnerable);
    CHECK(s.objectives_open == 2 && s.objectives_goals >= 2,
          "F3 opened Objectives with the level's own objectives, Escape having closed the Cheats panel first (%d, %d goals)", s.objectives_open, s.objectives_goals);
    CHECK(s.geometry_enabled, "Ctrl+F12 over the running level enabled geometry through the host key table, with a hardware renderer");
    CHECK(s.geometry.hooks > 0 && s.geometry.scene_hooks > 0,
          "the CMesh::Render override ran inside the lifted game once geometry was on (%u calls, %u from the scene traversal)", s.geometry.hooks,
          s.geometry.scene_hooks);
    CHECK(s.geometry.candidates > 0, "the level's meshes passed the main scene checks (%u)", s.geometry.candidates);
    CHECK(s.geometry.offered > 0 && s.geometry_packet && s.geometry_triangles > 0,
          "a static object of the level was selected and its geometry decoded (%u offered, %u triangles)", s.geometry.offered, s.geometry_triangles);
    CHECK(s.geometry_projected, "the selected object projects in front of the scene camera");
    CHECK(strstr(s.geometry_status, "Geometry ON") && strstr(s.geometry_status, "mesh calls"), "the visible status names the capture counters: %s", s.geometry_status);
    CHECK(s.geometry_disabled, "a second Ctrl+F12 switched geometry off");
    CHECK(s.console_shown && s.console_input_open == 0,
          "Ctrl+F11 ran the game's own handler: the console's edit box is shown and the game's input is off (shown %d, input %d)",
          s.console_shown, s.console_input_open);
    CHECK(!strcmp(s.console_text[0], "") && !strcmp(s.console_text[1], "WOX") && !strcmp(s.console_text[2], "WO") && !strcmp(s.console_text[3], "WOO"),
          "the edit box takes characters and Backspace as in retail (\"%s\", \"%s\", \"%s\", \"%s\")", s.console_text[0], s.console_text[1],
          s.console_text[2], s.console_text[3]);
    CHECK(s.console_ammo_before == 1 && s.console_ammo_after == 0,
          "Enter ran the game's own parser: WOO flipped g_bUnlimitedAmmo from the saved On (%d, then %d)", s.console_ammo_before, s.console_ammo_after);
    CHECK(s.console_closed && s.console_input_closed == 1,
          "a second Ctrl+F11 closed the console and gave the game its input back (closed %d, input %d)", s.console_closed, s.console_input_closed);
    log = read_log();
    CHECK(log != NULL, "the host log was written");
    if (log) {
        CHECK(strstr(log, "[patch117] applied") != NULL, "the official Patch 1.1 level fixes were applied to the level the LZ calls served");
        CHECK(strstr(log, "main camera") != NULL && strstr(log, "field of view 90") != NULL, "the main camera took the field of view of the settings");
        CHECK(strstr(log, "active AI: ") != NULL && strstr(log, "(limit 6)") != NULL,
              "Active AI ran on the game's own AI system with the limit of 6 animals");
        CHECK(strstr(log, "[cheats] active in") != NULL, "the cheats report what the session plays with");
        CHECK(strstr(log, "legacy 100 MB disk-space startup check bypassed") != NULL, "the legacy disk-space check was bypassed");
        log_end = strlen(log);
        free(log);
    }

    /* The same console on the software renderer, which presents the CPU picture the game's own RasterBlt writes into. */
    {
        state_t sw;
        memset(&sw, 0, sizeof sw);
        sw.frames = MENU_FRAMES + LEVEL_FRAMES;
        sw.pixels = 1;
        o.frame_limit = sw.frames;
        o.frame_hook = software_hook;
        o.hook_user = &sw;
        o.gpu = NULL;
        write_settings("");
        lx_boot_headless(&o, &r);
        CHECK(r.status == LX_BOOT_FRAME_PRESENTED, "the software renderer plays into the first level: %s (%s)", lx_boot_status_name(r.status), r.detail);
        CHECK(sw.console_shown && !strcmp(sw.console_text[3], "WOO"), "the console works on the software renderer too (shown %d, \"%s\")", sw.console_shown, sw.console_text[3]);
        CHECK(sw.console_white_typed >= 0 && sw.console_white_typed > sw.console_white_empty + 10 && sw.console_white_typed > sw.console_white_closed + 10,
              "the game's own edit box drew its text along the bottom left of the presented frame (%d bright pixels typed, %d empty, %d closed)",
              sw.console_white_typed, sw.console_white_empty, sw.console_white_closed);
        CHECK(sw.console_dark_empty > sw.console_dark_closed + 1000,
              "an open empty console carries its translucent backing over the scene (%d dark pixels empty, %d closed)", sw.console_dark_empty,
              sw.console_dark_closed);
        CHECK(sw.bones_flag == 1 && sw.bones_off_red >= 0 && sw.bones_on_red > sw.bones_off_red + 50,
              "BONES draws the physics boxes over the software picture in red, through GDI lines (%d red pixels on, %d off)", sw.bones_on_red,
              sw.bones_off_red);
        o.gpu = &k_recorder;
        o.frame_hook = hook;
        o.hook_user = &s;
    }

    /* The console commands, each on the running Beach. */
    {
        commands_state_t c;
        memset(&c, 0, sizeof c);
        c.frames = CMD_FIRST + CMD_FRAMES * (unsigned)COMMANDS + 10u;
        o.frame_limit = c.frames;
        o.frame_hook = commands_hook;
        o.hook_user = &c;
        write_settings("");
        log_end = log_size();
        lx_boot_headless(&o, &r);
        CHECK(r.status == LX_BOOT_FRAME_PRESENTED, "the guest runs the console commands: %s (%s)", lx_boot_status_name(r.status), r.detail);
        check_commands(&c);
        /* Boxes only meet once the game's clock, which follows real time, has run long enough: all three level runs count. */
        CHECK(s_pairs > 0, "the broad-phase lift hook of the official Patch 1.1 ran inside the lifted physics (%u pairs)", s_pairs);
        log = read_log();
        CHECK(log && strlen(log) >= log_end && strstr(log + log_end, "[console] ExecuteCheat 0x0040B6A0 (switch to 11, 1.0): 7 host entries") != NULL,
              "the host's entries are installed in 1.0's switch");
        CHECK(log && strstr(log + log_end, "TELE ignored: it takes x, y, z") && strstr(log + log_end, "Invulnerability Off (the game's console)"),
              "the refused TELE and the console's INVUL are logged");
        free(log);
        o.frame_hook = hook;
        o.hook_user = &s;
    }

    /* Direct Load: the original level selection of the main menu, opened by the game's own Ctrl+Shift+Q+W handler. */
    {
        direct_load_state_t d;
        memset(&d, 0, sizeof d);
        d.frames = MENU_FRAMES + 140;
        o.frame_limit = d.frames;
        o.frame_hook = direct_load_hook;
        o.hook_user = &d;
        write_settings("");
        lx_boot_headless(&o, &r);
        CHECK(r.status == LX_BOOT_FRAME_PRESENTED, "the guest reaches the main menu for Direct Load: %s (%s)", lx_boot_status_name(r.status), r.detail);
        CHECK(d.front_before == VT_MAIN_WND_116 && d.front_open == VT_DIRECT_LOAD_116 && d.depth_open == 2,
              "Ctrl+Shift+Q+W opened the game's Direct Load window over the main menu (front %08X, then %08X at depth %u)", d.front_before,
              d.front_open, d.depth_open);
        CHECK(d.front_closed == VT_MAIN_WND_116 && d.depth_closed == 1, "Escape closed it and left the main menu in front (%08X, depth %u)",
              d.front_closed, d.depth_closed);
        log = read_log();
        CHECK(log && strstr(log + log_end, "scene listing") != NULL && strstr(log + log_end, "scene(s), 0 excluded") != NULL,
              "Direct Load enumerated the scene files of data through the host's listing, which left no excluded scene out of the campaign's");
        free(log);
        o.frame_hook = hook;
        o.hook_user = &s;
    }

    /* A custom level opens on its main menu and loads nothing by itself. New Game loads the scene the package names (the launcher's
     * for a package without an fm.ini, the fm.ini's StartLevel, which may be a scene of the original game), with Skip Intro on or
     * off; after the load ends the main menu is still the package's and New Game works again; the game's Direct Load lists the
     * package's scene besides the game's. */
    {
        jpt_custom_level_request_t request;
        startup_state_t st;
        direct_load_state_t d;
        int campaign_scenes, package_scenes;
        memset(&request, 0, sizeof request);
        snprintf(request.package, sizeof request.package, "synth");
        snprintf(request.scene, sizeof request.scene, "%s", SYNTH_SCENE);
        CHECK(make_synthetic_package("synth", NULL) && make_synthetic_package("synthfm", "BE.SCN|1"),
              "the synthetic packages are written under the test's own user folder");
        log = read_log();
        campaign_scenes = listed_scenes(log ? strstr(log, "scene listing") : NULL);
        free(log);
        o.custom_level = &request;
        o.frame_hook = startup_hook;
        o.hook_user = &st;

        for (int skip = 0; skip < 2; skip++) {
            memset(&st, 0, sizeof st);
            st.again = 1;
            o.frame_limit = st.frames = MENU_FRAMES + STARTUP_AGAIN_END;
            write_settings(skip ? "skip_intro = on\n" : "");
            log_end = st.log_from = log_size();
            lx_boot_headless(&o, &r);
            CHECK(r.status == LX_BOOT_FRAME_PRESENTED, "the guest starts a custom level (Skip Intro %s): %s (%s)", skip ? "on" : "off",
                  lx_boot_status_name(r.status), r.detail);
            CHECK(st.menu_front && !st.loaded_before_click, "the main menu is in front and no scene was loaded before New Game (menu %d, loaded %d)",
                  st.menu_front, st.loaded_before_click);
            log = read_log();
            CHECK(log && strlen(log) >= log_end && occurrences(log + log_end, "New Game of synth: loading " SYNTH_SCENE) >= 2,
                  "New Game loaded the package's scene, and again after the load ended (Skip Intro %s; in front before Enter %08X, before the second New Game %08X)",
                  skip ? "on" : "off", st.front_before_dismiss, st.front_before_again);
            CHECK(log && strstr(log + log_end, "scene=BE.SCN") == NULL && strstr(log + log_end, "BE.SCN was not loaded") == NULL,
                  "the retail Beach was not started for the package (Skip Intro %s)", skip ? "on" : "off");
            free(log);
        }

        snprintf(request.package, sizeof request.package, "synthfm");
        memset(&st, 0, sizeof st);
        o.frame_limit = st.frames = MENU_FRAMES + LEVEL_FRAMES;
        write_settings("");
        log_end = log_size();
        lx_boot_headless(&o, &r);
        log = read_log();
        CHECK(r.status == LX_BOOT_FRAME_PRESENTED && st.world != 0 && st.player != 0,
              "a StartLevel naming a scene of the original game plays it inside the package's session (%s, world %08X, player %08X)",
              lx_boot_status_name(r.status), st.world, st.player);
        CHECK(log && strlen(log) >= log_end && strstr(log + log_end, "New Game of synthfm: loading BE.SCN") != NULL,
              "New Game loaded the scene the fm.ini names");
        free(log);

        snprintf(request.package, sizeof request.package, "synth");
        memset(&d, 0, sizeof d);
        o.frame_hook = direct_load_hook;
        o.hook_user = &d;
        o.frame_limit = d.frames = MENU_FRAMES + 140;
        log_end = log_size();
        lx_boot_headless(&o, &r);
        CHECK(r.status == LX_BOOT_FRAME_PRESENTED && d.front_open == VT_DIRECT_LOAD_116,
              "Direct Load opens over a custom level's main menu (%s, front %08X)", lx_boot_status_name(r.status), d.front_open);
        log = read_log();
        package_scenes = log && strlen(log) >= log_end ? listed_scenes(log + log_end) : -1;
        CHECK(campaign_scenes > 0 && package_scenes == campaign_scenes + 1,
              "Direct Load lists the package's scene besides the game's (%d scenes, the campaign's %d)", package_scenes, campaign_scenes);
        free(log);
        o.custom_level = NULL;
        o.frame_hook = hook;
        o.hook_user = &s;
    }

    /* Skip Intro: the opening is answered through the game's own no-video path. */
    memset(&s, 0, sizeof s);
    s.frames = 20;
    o.frame_limit = s.frames;
    write_settings("skip_intro = on\n");
    lx_boot_headless(&o, &r);
    CHECK(r.status == LX_BOOT_FRAME_PRESENTED, "the guest still starts with Skip Intro on: %s (%s)", lx_boot_status_name(r.status), r.detail);
    log = read_log();
    CHECK(log && strlen(log) >= log_end && strstr(log + log_end, "tpassintro.smk skipped (Skip Intro)") != NULL, "Skip Intro answered the opening through the game's no-video branch");
    free(log);

    /* A language: the menu labels of the game's DDF files come from a translated copy in the cache, the game's text by string id. */
    memset(&s, 0, sizeof s);
    s.frames = MENU_FRAMES;
    o.frame_limit = s.frames;
    {
        FILE* f = fopen(SETTINGS_FILE, "wb");
        if (f) {
            fputs("language = fr\n", f);
            fclose(f);
        }
    }
    lx_boot_headless(&o, &r);
    CHECK(r.status == LX_BOOT_FRAME_PRESENTED, "the guest starts in French: %s (%s)", lx_boot_status_name(r.status), r.detail);
    log = read_log();
    CHECK(log && strlen(log) >= log_end && strstr(log + log_end, "[l10n] language fr: game text") != NULL,
          "the language's game text, subtitles and interface are loaded");
    CHECK(log && strstr(log + log_end, "mainscreen.ddf") == NULL, "the game opened its menu DDF through the translation layer without a failure");
    free(log);

    printf("linux_features_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
