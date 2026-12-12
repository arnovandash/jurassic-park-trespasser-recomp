/* The game's own cheat console (Ctrl+F11) and level selection (Ctrl+Shift+Q+W): the retail code that runs them in each of the four
 * profiles' guest images, the host's key routing that must leave it alone, and the scene listing that must not offer excluded
 * content, and LOC's text drawn into a memory bitmap (Windows). The same source runs on Windows and Linux. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>

#include "loc_text.h"
#endif
#include "console_cheats_policy.h"
#include "gamepad_policy.h"
#include "host_policy.h"
#include "jpt_content_exclusion.h"

#ifndef JPT_SOURCE_DIR
#define JPT_SOURCE_DIR "."
#endif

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

enum { DOWN = 0x100, UP = 0x101, VK_SHIFT_ = 0x10, VK_CONTROL_ = 0x11, VK_F10_ = 0x79, VK_F11_ = 0x7A, VK_F12_ = 0x7B };

typedef struct {
    uint32_t va, size, raw;
} section_t;

typedef struct {
    uint8_t* bytes;
    size_t size;
    section_t sections[16];
    int count;
} image_t;

static uint32_t read32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int image_load(image_t* image, const char* path) {
    FILE* f = fopen(path, "rb");
    uint32_t pe;
    memset(image, 0, sizeof *image);
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    image->size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    image->bytes = (uint8_t*)malloc(image->size ? image->size : 1);
    if (!image->bytes || image->size < 0x400 || fread(image->bytes, 1, image->size, f) != image->size) {
        fclose(f);
        free(image->bytes);
        image->bytes = NULL;
        return 0;
    }
    fclose(f);
    pe = read32(image->bytes + 0x3C);
    if (pe + 0x18 > image->size) return 0;
    for (int i = 0; i < (int)(image->bytes[pe + 6] | (image->bytes[pe + 7] << 8)) && i < 16; i++) {
        const uint8_t* s = image->bytes + pe + 24 + (image->bytes[pe + 20] | (image->bytes[pe + 21] << 8)) + (size_t)i * 40;
        if ((size_t)(s - image->bytes) + 40 > image->size) break;
        image->sections[i].va = read32(s + 12);
        image->sections[i].size = read32(s + 16);
        image->sections[i].raw = read32(s + 20);
        image->count = i + 1;
    }
    return 1;
}

static const uint8_t* image_at(const image_t* image, uint32_t va, uint32_t bytes) {
    const uint32_t rva = va - 0x00400000u;
    for (int i = 0; i < image->count; i++) {
        const section_t* s = &image->sections[i];
        if (rva >= s->va && rva + bytes <= s->va + s->size && (size_t)s->raw + (rva - s->va) + bytes <= image->size)
            return image->bytes + s->raw + (rva - s->va);
    }
    return NULL;
}

/* Hex bytes, "??" for any byte; spaces are ignored. */
static size_t pattern_parse(const char* text, uint8_t* bytes, uint8_t* mask, size_t cap) {
    size_t n = 0;
    for (const char* p = text; *p;) {
        unsigned v;
        if (*p == ' ') {
            p++;
            continue;
        }
        if (n >= cap) return 0;
        if (p[0] == '?' && p[1] == '?') {
            bytes[n] = 0;
            mask[n++] = 0;
            p += 2;
            continue;
        }
        if (sscanf(p, "%2x", &v) != 1) return 0;
        bytes[n] = (uint8_t)v;
        mask[n++] = 0xFF;
        p += 2;
    }
    return n;
}

/* The VA of the only match of the pattern in the image, 0 when there is none or more than one. */
static uint32_t pattern_only(const image_t* image, const char* text) {
    uint8_t bytes[128], mask[128];
    const size_t n = pattern_parse(text, bytes, mask, sizeof bytes);
    uint32_t found = 0;
    int matches = 0;
    if (!n) return 0;
    for (int i = 0; i < image->count; i++) {
        const section_t* s = &image->sections[i];
        if ((size_t)s->raw + s->size > image->size || s->size < n) continue;
        for (uint32_t at = 0; at + n <= s->size; at++) {
            const uint8_t* p = image->bytes + s->raw + at;
            size_t k = 0;
            while (k < n && (p[k] & mask[k]) == (bytes[k] & mask[k])) k++;
            if (k == n) {
                found = 0x00400000u + s->va + at;
                matches++;
            }
        }
    }
    return matches == 1 ? found : 0;
}

static int string_at(const image_t* image, uint32_t va, const char* text) {
    const uint8_t* p = image_at(image, va, (uint32_t)strlen(text) + 1);
    return p && !strcmp((const char*)p, text);
}

/* The start of CGameWnd::OnKey's dispatch: Ctrl and Shift are read with GetAsyncKeyState, the key is looked up in a byte
 * table and jumps through a table of cases. */
#define ON_KEY_DISPATCH "8D41E5 3DA2000000 0F87 ?? ?? ?? ?? 33D2 8A90 ?? ?? ?? ?? FF2495 ?? ?? ?? ??"
/* The F11 case: with Ctrl held (GetAsyncKeyState(VK_CONTROL) < 0) and a console window that is not active it opens the console;
 * active, it closes it. Without Ctrl the case leaves. */
#define F11_CASE "6A11 FF15 ?? ?? ?? ?? 6685C0 0F8D ?? ?? ?? ?? 8B4E38 8B01 FF5028 85C0 74 ??"
/* The main menu's OnKey (0x00415550 in 1.0.116): acts on a key-up (arg2 == 0) of W with Q, Shift and Ctrl down, and runs Direct Load. */
#define MENU_CHORD                                                                                                      \
    "8B442408 85C0 56 57 8BF1 7547 837C240C57 7540 8B3D ?? ?? ?? ?? 6A51 FFD7 6685C0 7D31 6A10 FFD7 6685C0 7D28 6A11 " \
    "FFD7 6685C0 7D1F 8B463885C0 7411 C605 ?? ?? ?? ?? 01 8B4E38 8B01 6A00 FF502C 8BCE E8 ?? ?? ?? ?? 5F 5E C21000"

static const struct {
    const char* name;
    uint32_t id;
} k_cheats[] = { { "BONES", 0 }, { "INVUL", 1 }, { "LOC", 2 }, { "TELE", 3 },  { "TNEXT", 4 },       { "GORE", 5 },
                 { "IMOUSE", 6 }, { "WIN", 7 },   { "SORT", 8 }, { "WOO", 9 },  { "BIONICWOMAN", 10 }, { "DINOS", 11 } };

/* The VA of the table of { name, id } pairs whose first name is BONES, 0 when there is none. */
static uint32_t cheat_table(const image_t* image) {
    const uint32_t bones = pattern_only(image, "00 42 4F 4E 45 53 00");
    for (int s = 0; s < image->count && bones; s++) {
        const section_t* sec = &image->sections[s];
        if ((size_t)sec->raw + sec->size > image->size) continue;
        for (uint32_t k = 0; k + 8 <= sec->size; k += 4) {
            const uint8_t* q = image->bytes + sec->raw + k;
            if (read32(q) == bones + 1 && read32(q + 4) == 0) return 0x00400000u + sec->va + k;
        }
    }
    return 0;
}

static void test_retail_code(const char* id) {
    char path[512];
    image_t image;
    uint32_t dispatch, chord, f11, table, jumps, names, direct_load = 0, first = 0;
    const uint8_t* p;
    const uint8_t* entry;
    int scn = 0;
    snprintf(path, sizeof path, "%s/game/versions/%s/guest.img", JPT_SOURCE_DIR, id);
    if (!image_load(&image, path)) {
        printf("original_cheats_tests: %s DATA UNAVAILABLE (guest.img is not installed)\n", id);
        return;
    }
    dispatch = pattern_only(&image, ON_KEY_DISPATCH);
    CHECK(dispatch, "%s: CGameWnd::OnKey's key dispatch is in the image once", id);
    f11 = pattern_only(&image, F11_CASE);
    CHECK(f11, "%s: the F11 case tests Ctrl and toggles the console window, once in the image", id);
    p = dispatch ? image_at(&image, dispatch, 29) : NULL;
    if (p && f11) {
        table = read32(p + 18);
        jumps = read32(p + 25);
        CHECK(image_at(&image, table, 0xA3) && image_at(&image, jumps, 32), "%s: the key table and the case table are mapped", id);
        p = image_at(&image, table + (VK_F11_ - 0x1B), 1);
        entry = image_at(&image, jumps + 4 * 3, 4);
        CHECK(p && *p == 3 && entry && read32(entry) == f11, "%s: F11 selects case 3, the console toggle at 0x%08X", id, f11);
        p = image_at(&image, table + (VK_F10_ - 0x1B), 1);
        CHECK(p && *p == 7, "%s: F10 does nothing in the game (the host's cheats own it)", id);
        p = image_at(&image, table + (VK_F12_ - 0x1B), 1);
        CHECK(p && *p == 4, "%s: F12 is a different case (the game's controls window)", id);
    }
    chord = pattern_only(&image, MENU_CHORD);
    CHECK(chord, "%s: the main menu's Ctrl+Shift+Q+W chord is in the image once", id);
    if (chord) {
        p = image_at(&image, chord + 0x4E, 5);
        direct_load = p && p[0] == 0xE8 ? chord + 0x4E + 5 + read32(p + 1) : 0;
        p = direct_load ? image_at(&image, direct_load, 0x800) : NULL;
        for (uint32_t i = 0; p && i + 5 <= 0x800; i++)
            if (p[i] == 0xBF && string_at(&image, read32(p + i + 1), "*.scn")) {
                scn = 1;
                first = direct_load + i;
                break;
            }
        CHECK(scn, "%s: the chord opens Direct Load, which lists *.scn (reference at 0x%08X)", id, first);
    }
    names = cheat_table(&image);
    CHECK(names, "%s: the game's cheat table starts at BONES", id);
    for (size_t i = 0; names && i < sizeof k_cheats / sizeof k_cheats[0]; i++) {
        const uint8_t* e = image_at(&image, names + (uint32_t)(8 * i), 8);
        CHECK(e && string_at(&image, read32(e), k_cheats[i].name) && read32(e + 4) == k_cheats[i].id,
              "%s: cheat %s is entry %u of the game's own table", id, k_cheats[i].name, (unsigned)k_cheats[i].id);
    }
    free(image.bytes);
}

/* CGameWnd's console handler (vtable slot 13): Enter copies the line and calls ExecuteCheat. */
#define CONSOLE_HANDLER "8B 44 24 08 81 EC 00 01 00 00 83 F8 0D 53 8B D9 74"

static const struct {
    const char* id;
    uint32_t vtable, handler, parser, names, jumps, exit, gore_default;
    int last_case, null_checked, tele_compiled;
} k_layouts[] = {
    { "en-116", 0x00645C3C, 0x0040BBC0, 0x0040B6A0, 0x00660180, 0x0040B8DC, 0x0040B8CF, 0x0040B767, 11, 0, 0 },
    { "ru-116", 0x00645C3C, 0x0040BBC0, 0x0040B6A0, 0x00660180, 0x0040B8DC, 0x0040B8CF, 0x0040B767, 11, 0, 0 },
    { "es-117", 0x00647C3C, 0x0040BCE0, 0x0040B760, 0x00662058, 0x0040B9DC, 0x0040B9D1, 0, 10, 1, 1 },
    { "ptbr-117", 0x00649C3C, 0x0040BED0, 0x0040B960, 0x00664058, 0x0040BBE4, 0x0040BBD9, 0, 10, 1, 1 },
};

/* What console_cheats_install reads from each release's own code: the parser behind the console handler, its table, its switch,
 * the slots retail compiled out and the store of 1.0's GORE without a value. */
static void test_parser_layout(size_t k) {
    char path[512];
    image_t image;
    cc_parser_t p;
    const uint8_t* code;
    uint32_t handler, parser, vtable_slot = 0;
    snprintf(path, sizeof path, "%s/game/versions/%s/guest.img", JPT_SOURCE_DIR, k_layouts[k].id);
    if (!image_load(&image, path)) return;
    handler = pattern_only(&image, CONSOLE_HANDLER);
    CHECK(handler == k_layouts[k].handler, "%s: the console handler is at 0x%08X (0x%08X)", k_layouts[k].id, k_layouts[k].handler, handler);
    for (int s = 0; s < image.count && handler; s++) {
        const section_t* sec = &image.sections[s];
        for (uint32_t at = 0; at + 4 <= sec->size && (size_t)sec->raw + at + 4 <= image.size; at += 4)
            if (read32(image.bytes + sec->raw + at) == handler) vtable_slot = 0x00400000u + sec->va + at;
    }
    CHECK(vtable_slot == k_layouts[k].vtable + 0x34u, "%s: it is CGameWnd's vtable slot 13 (0x%08X)", k_layouts[k].id, vtable_slot);
    code = image_at(&image, handler, CC_HANDLER_BYTES);
    parser = cc_handler_parser(code, CC_HANDLER_BYTES, handler);
    CHECK(parser == k_layouts[k].parser, "%s: Enter calls ExecuteCheat at 0x%08X (0x%08X)", k_layouts[k].id, k_layouts[k].parser, parser);
    code = image_at(&image, parser, CC_PARSER_BYTES);
    CHECK(cc_decode_parser(code, CC_PARSER_BYTES, parser, &p) && p.names == k_layouts[k].names && p.names == cheat_table(&image) &&
              p.jumps == k_layouts[k].jumps && p.exit == k_layouts[k].exit && p.last_case == k_layouts[k].last_case &&
              p.null_checked == k_layouts[k].null_checked && p.arg == (p.null_checked ? CC_ARG_ESI : CC_ARG_EBP),
          "%s: ExecuteCheat's table 0x%08X, switch 0x%08X to %d, exit 0x%08X", k_layouts[k].id, p.names, p.jumps, p.last_case, p.exit);
    code = image_at(&image, p.count, 4);
    CHECK(code && read32(code) == CC_COMMANDS, "%s: the table lists the %d commands", k_layouts[k].id, CC_COMMANDS);
    if (p.jumps && (code = image_at(&image, p.jumps, 4u * (uint32_t)(p.last_case + 1))) != NULL) {
        CHECK(read32(code + 4u * CC_INVUL) == p.exit, "%s: INVUL's case was compiled out", k_layouts[k].id);
        CHECK((read32(code + 4u * CC_TELE) == p.exit) == !k_layouts[k].tele_compiled, "%s: TELE's case is %s", k_layouts[k].id,
              k_layouts[k].tele_compiled ? "compiled in (1.1)" : "compiled out (1.0)");
        for (int i = 0; i <= p.last_case; i++)
            if (i != CC_INVUL && !(i == CC_TELE && !k_layouts[k].tele_compiled))
                CHECK(read32(code + 4u * (uint32_t)i) != p.exit && read32(code + 4u * (uint32_t)i) > parser &&
                          read32(code + 4u * (uint32_t)i) < p.jumps,
                      "%s: command %d has its own case inside ExecuteCheat", k_layouts[k].id, i);
        {
            const uint32_t gore = read32(code + 4u * CC_GORE);
            const uint8_t* gore_case = image_at(&image, gore, 0x24);
            CHECK(cc_gore_default(gore_case, 0x24, gore) == k_layouts[k].gore_default,
                  "%s: GORE without a value stores 2 at 0x%08X (1.0) or tests its text itself (1.1)", k_layouts[k].id, k_layouts[k].gore_default);
        }
    }
    CHECK(!cc_decode_parser(image_at(&image, handler, CC_PARSER_BYTES), CC_PARSER_BYTES, handler, &p) &&
              !cc_handler_parser(image_at(&image, parser, CC_HANDLER_BYTES), CC_HANDLER_BYTES, parser),
          "%s: other code is not taken for the parser or the handler", k_layouts[k].id);
    free(image.bytes);
}

static void test_all_profiles(void) {
    static const char* const profiles[] = { "en-116", "ru-116", "es-117", "ptbr-117" };
    for (size_t i = 0; i < sizeof profiles / sizeof profiles[0]; i++) test_retail_code(profiles[i]);
    for (size_t i = 0; i < sizeof k_layouts / sizeof k_layouts[0]; i++) test_parser_layout(i);
}

/* The rules the host's entries apply to a command's text before the game's own case runs. */
static void test_argument_rules(void) {
    float at[3];
    char word[64];
    CHECK(cc_tele_position("10, -20.5, 30", at) && at[0] == 10.0f && at[1] == -20.5f && at[2] == 30.0f, "TELE x, y, z (the source's \"%%f, %%f, %%f\")");
    CHECK(cc_tele_position("1,2,3", at) && cc_tele_position("  1,   2,3", at) && !cc_tele_position("1 ,2,3", at),
          "a comma follows each number; the spaces after it are optional, as for sscanf");
    CHECK(!cc_tele_position(NULL, at) && !cc_tele_position("", at) && !cc_tele_position("10 20 30", at) && !cc_tele_position("10, 20", at) &&
              !cc_tele_position("a, b, c", at),
          "a missing, short or unreadable position does not teleport (retail would read garbage or crash)");
    CHECK(!cc_tele_position("1e40, 0, 0", at) && !cc_tele_position("nan, 0, 0", at) && !cc_tele_position("0, inf, 0", at),
          "nor does a position that is not a finite float");
    CHECK(cc_sort_word_fits("BTF") && cc_sort_word_fits("  FTB  ") && cc_sort_word_fits("other"), "SORT's word, compared by the game itself");
    memset(word, 'A', sizeof word);
    word[49] = 0;
    CHECK(cc_sort_word_fits(word), "49 characters fit SORT's char[50]");
    word[49] = 'A';
    word[50] = 0;
    CHECK(!cc_sort_word_fits(word) && !cc_sort_word_fits(NULL) && !cc_sort_word_fits("   "), "50 would overrun it; no word is refused");
    CHECK(cc_bionic_toggle(1.0f) == 0.30f && cc_bionic_toggle(0.30f) == 1.0f && cc_bionic_toggle(0.5f) == 1.0f,
          "BIONICWOMAN: full speed to 0.3, anything else back to full speed");
    CHECK(cc_command_is("dinos", "DINOS") && cc_command_is("DiNoS extra words", "DINOS") && !cc_command_is("DINOSAUR", "DINOS") &&
              !cc_command_is("DINO", "DINOS") && !cc_command_is(" DINOS", "DINOS") && !cc_command_is(NULL, "DINOS"),
          "a command is the word before the first space, case ignored, as the parser's strchr and _strcmpi");
}

static key_action_t press(unsigned msg, unsigned vk, int repeat, int ctrl, int alt) { return key_policy(msg, vk, repeat, ctrl, alt); }

static void test_console_chord_routing(void) {
    key_policy_set_quick_keys(0, 0);
    CHECK(press(DOWN, VK_CONTROL_, 0, 1, 0) == KEY_TO_GAME && press(UP, VK_CONTROL_, 1, 0, 0) == KEY_TO_GAME,
          "Ctrl itself reaches the game, whose chord reads it");
    CHECK(press(DOWN, VK_F11_, 0, 1, 0) == KEY_TO_GAME, "Ctrl+F11 reaches the game's console");
    CHECK(press(DOWN, VK_F11_, 1, 1, 0) == KEY_DROP, "a held Ctrl+F11 does not toggle it again");
    CHECK(press(UP, VK_F11_, 1, 1, 0) == KEY_TO_GAME && press(UP, VK_F11_, 0, 1, 0) == KEY_TO_GAME,
          "its key-up reaches the game, so no key stays held on either host");
    CHECK(press(DOWN, VK_F11_, 0, 1, 1) == KEY_DROP && press(0x104, VK_F11_, 0, 1, 1) == KEY_DROP,
          "Ctrl+Alt+F11 is dropped");
    CHECK(press(DOWN, VK_F11_, 0, 0, 0) == KEY_HOST_FULLSCREEN && press(DOWN, VK_F11_, 1, 0, 0) == KEY_DROP,
          "F11 alone stays the fullscreen toggle, once per press");
    for (int mods = 0; mods < 4; mods++)
        CHECK(press(DOWN, VK_F11_, 0, mods & 1, mods >> 1) != KEY_HOST_GEOMETRY, "F11 is never the geometry diagnostic");
    CHECK(press(DOWN, VK_F12_, 0, 1, 0) == KEY_HOST_GEOMETRY && press(DOWN, VK_F12_, 0, 0, 0) == KEY_DROP &&
              press(DOWN, VK_F12_, 1, 1, 0) == KEY_DROP,
          "Ctrl+F12 stays the geometry diagnostic, once per press");
    CHECK(press(DOWN, VK_F10_, 0, 1, 0) == KEY_HOST_CHEATS && press(DOWN, VK_F10_, 0, 0, 0) == KEY_HOST_CHEATS,
          "F10 stays the modern cheat menu, with or without Ctrl");
    key_policy_set_quick_keys(VK_F11_, 0);
    CHECK(press(DOWN, VK_F11_, 0, 1, 0) == KEY_TO_GAME, "a Quick key on F11 never takes the console's Ctrl+F11");
    key_policy_set_quick_keys(0, 0);
}

static void test_level_select_chord_routing(void) {
    static const unsigned keys[] = { VK_CONTROL_, VK_SHIFT_, 'Q', 'W' };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        CHECK(press(DOWN, keys[i], 0, 1, 0) == KEY_TO_GAME && press(UP, keys[i], 1, 1, 0) == KEY_TO_GAME,
              "key 0x%02X of Ctrl+Shift+Q+W reaches the game", keys[i]);
    CHECK(key_is_menu_chord('Q', 1, 1) && key_is_menu_chord('W', 1, 1), "Ctrl+Shift with Q or W is the game's chord");
    CHECK(!key_is_menu_chord('W', 0, 1) && !key_is_menu_chord('W', 1, 0) && !key_is_menu_chord('W', 0, 0),
          "W with fewer modifiers is a movement key");
    for (unsigned vk = 0; vk < 256; vk++)
        CHECK(vk == 'Q' || vk == 'W' ? key_is_menu_chord(vk, 1, 1) : !key_is_menu_chord(vk, 1, 1),
              "only Q and W belong to the chord (0x%02X)", vk);
}

static void test_scene_listing(void) {
    CHECK(jpt_content_scene_pattern("data\\*.scn") && jpt_content_scene_pattern("DATA\\*.SCN") && jpt_content_scene_pattern("*.scn"),
          "the game's Direct Load pattern lists scenes");
    CHECK(!jpt_content_scene_pattern("data\\SAVEGAME.*") && !jpt_content_scene_pattern("data\\*.wtd") &&
              !jpt_content_scene_pattern("") && !jpt_content_scene_pattern(NULL),
          "no other listing is a scene listing");
    CHECK(jpt_content_excluded_name("MegaJungle.scn") && jpt_content_excluded_name("MEGA-JUNGLE.SCN"),
          "an excluded scene is matched whole, in any case and spelling");
    CHECK(!jpt_content_excluded_name("BE.SCN") && !jpt_content_excluded_name("IT.SCN") && !jpt_content_excluded_name("megajungle2.scn"),
          "the campaign's scenes and a different name are listed");
}

static char* read_text(const char* relative) {
    char path[512];
    FILE* f;
    long n;
    char* text;
    snprintf(path, sizeof path, "%s/%s", JPT_SOURCE_DIR, relative);
    f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = (char*)calloc((size_t)n + 1, 1);
    if (text && fread(text, 1, (size_t)n, f) != (size_t)n) {
        free(text);
        text = NULL;
    }
    fclose(f);
    return text;
}

/* Both hosts hand the game its keys and its listing unchanged: what they must and must not contain. */
static void test_host_sources(void) {
    char* window = read_text("src/host/window_host.c");
    char* hostkeys = read_text("src/linux/linux_hostkeys.c");
    char* user32 = read_text("src/linux/linux_user32.c");
    char* shim = read_text("src/host/io_trace.c");
    char* hle = read_text("src/linux/linux_hle.c");
    char* menu = read_text("src/host/gamepad_menu.c");
    char* debug = read_text("src/host/debug_menu.c");
    char* cheats = read_text("src/host/cheats.c");
    char* console = read_text("src/host/debug_menu.c");
    char* text = read_text("src/host/game_text.c");
    char* gdi = read_text("src/linux/linux_gdi32.c");
    if (console && text && gdi) {
        CHECK(strstr(console, "host_delete_gdi_object(font_word);") && strstr(console, "guest_write32(control + EDIT_FONT, 0);"),
              "the console's old GDI font is freed by its owner's rule when the box is refitted, and its slot cleared");
        CHECK(strstr(text, "g_cur_func == LOC_TEXT_VA") && strstr(text, "loc_text_draw(") && strstr(gdi, "s_text_boost && s_text_boost()") &&
                  strstr(gdi, "loc_text_run(dc, &t, x, y, s, n)"),
              "LOC's text is drawn on both hosts by the function that prints it, with its own colours and background");
    }
    free(console);
    free(text);
    free(gdi);
    if (!window || !hostkeys || !user32 || !shim || !hle || !menu || !debug || !cheats) {
        printf("original_cheats_tests: host sources not found, source checks skipped\n");
    } else {
        CHECK(!strstr(window, "VK_F11) & 0x8000") && !strstr(window, "msg->wParam == VK_F11") && strstr(window, "Ctrl+F12 (%s)"),
              "Windows: only Ctrl+F12 reaches the geometry diagnostic, by message, pump or keyboard state");
        CHECK(!strstr(hostkeys, "Ctrl+F11") && strstr(hostkeys, "\"Ctrl+F12\""), "Linux: the geometry diagnostic has no Ctrl+F11 alias");
        CHECK(strstr(window, "(GetKeyState(VK_SHIFT) & 0x8000) != 0, ctrl, GetTickCount()") &&
                  strstr(user32, "gamepad_menu_key_event(vk, ev->down, ev->repeat, (s_keys[0x10] & 0x80) != 0, ctrl,"),
              "both hosts hand the menu the Ctrl state, so the chord's W is not navigation");
        CHECK(strstr(menu, "key_is_menu_chord(vk, ctrl, shift)"), "the menu uses the shared level-select chord policy");
        CHECK(strstr(shim, "jpt_content_scene_pattern(pattern)") && strstr(shim, "jpt_content_excluded_name(found->cFileName)") &&
                  strstr(shim, "h == s_scene_list"),
              "Windows: Direct Load's listing (FindFirstFileA, FindNextFileA) leaves out excluded scenes");
        CHECK(strstr(hle, "jpt_content_scene_pattern(c->pattern) && jpt_content_excluded_name(name)") != NULL,
              "Linux: the listing (kernel32 and the C runtime alike) leaves out excluded scenes");
        CHECK(strstr(debug, "!jpt_content_excluded_name(name)"), "the cheats menu's Level Select leaves them out too");
        {
            const char* applied = strstr(cheats, "void cheats_frame(");
            const char* adopted = applied ? strstr(applied, "adopt_console_flags(should);") : NULL;
            CHECK(strstr(cheats, "static void adopt_console_flags(int should)") && applied && adopted && strstr(applied, "apply_flags(should);") &&
                      strstr(applied, "apply_flags(should);") < adopted,
                  "the cheat session adopts what the console's WOO and DINOS leave in the flags F10 also holds, after this level's values are applied");
        }
    }
    free(window);
    free(hostkeys);
    free(user32);
    free(shim);
    free(hle);
    free(menu);
    free(debug);
    free(cheats);
}

/* The console's restored commands are installed on both hosts and share the game's state with F10. */
static void test_console_wiring(void) {
    char* features = read_text("src/host/guest_features.c");
    char* console = read_text("src/host/console_cheats.c");
    char* actions = read_text("src/host/level_actions.c");
    char* cheats = read_text("src/host/cheats.c");
    if (!features || !console || !actions || !cheats) {
        printf("original_cheats_tests: host sources not found, wiring checks skipped\n");
    } else {
        CHECK(strstr(features, "console_cheats_install();") != NULL, "guest_features_install, shared by both hosts, installs the console's entries");
        CHECK(strstr(console, "guest_host_code_register(") && strstr(console, "g_alias_entry = label;") &&
                  strstr(console, "guest_write_image32(S.p.jumps"),
              "the entries are guest code in the parser's own switch, and end inside the original parser");
        CHECK(strstr(console, "debug_menu_teleport(at, g_esp)") && strstr(console, "cheats_console_invulnerable()") &&
                  strstr(console, "cheats_freeze_ai(frozen)"),
              "TELE reuses F10's teleport, INVUL and DINOS F10's session state");
        CHECK(strstr(actions, "actions_speed() * s_bionic") && strstr(actions, "la_speed_step(&A.state.speed, passed / s_bionic)"),
              "BIONICWOMAN's factor is layered over the CE speed actions, whose own timing stays in real seconds");
        CHECK(strstr(cheats, "remember(JPT_CHEAT_INVULNERABLE, !on);") != NULL, "the console's INVUL is kept by the F10 session");
    }
    free(features);
    free(console);
    free(actions);
    free(cheats);
}

/* The cheat names live in the game's table only: the host holds no second parser. */
static void test_no_second_parser(void) {
    static const char* const files[] = { "src/host/cheats.c",          "src/host/cheats_policy.c",        "src/host/debug_menu.c",
                                         "src/host/debug_menu_policy.c", "src/host/window_host.c",          "src/linux/linux_hostkeys.c",
                                         "src/host/console_cheats.c",  "src/host/console_cheats_policy.c" };
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        char* text = read_text(files[f]);
        if (!text) {
            printf("original_cheats_tests: %s not found, parser check skipped\n", files[f]);
            continue;
        }
        for (size_t i = 0; i < sizeof k_cheats / sizeof k_cheats[0]; i++) {
            char quoted[32];
            snprintf(quoted, sizeof quoted, "\"%s\"", k_cheats[i].name);
            CHECK(!strstr(text, quoted), "%s has no parser entry for %s", files[f], k_cheats[i].name);
        }
        free(text);
    }
}

#ifdef _WIN32
enum { CANVAS_W = 640, CANVAS_H = 160, SCENE = 0x404040, WHITE = 0xFFFFFF };

typedef struct {
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous;
    unsigned* bits;
} canvas_t;

static int canvas_open(canvas_t* c) {
    BITMAPINFO bmi;
    memset(c, 0, sizeof *c);
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = CANVAS_W;
    bmi.bmiHeader.biHeight = -CANVAS_H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    c->dc = CreateCompatibleDC(NULL);
    if (!c->dc) return 0;
    c->bitmap = CreateDIBSection(c->dc, &bmi, DIB_RGB_COLORS, (void**)&c->bits, NULL, 0);
    if (!c->bitmap || !c->bits) return 0;
    c->previous = SelectObject(c->dc, c->bitmap);
    for (int i = 0; i < CANVAS_W * CANVAS_H; i++) c->bits[i] = SCENE;
    return 1;
}

static void canvas_close(canvas_t* c) {
    if (c->dc && c->previous) SelectObject(c->dc, c->previous);
    if (c->bitmap) DeleteObject(c->bitmap);
    if (c->dc) DeleteDC(c->dc);
    memset(c, 0, sizeof *c);
}

typedef struct {
    int white, black, scene, left, top, right, bottom;
} ink_t;

static ink_t ink_of(const canvas_t* c) {
    ink_t k = { 0, 0, 0, CANVAS_W, CANVAS_H, -1, -1 };
    for (int y = 0; y < CANVAS_H; y++)
        for (int x = 0; x < CANVAS_W; x++) {
            const unsigned p = c->bits[y * CANVAS_W + x] & 0xFFFFFFu;
            k.scene += p == SCENE;
            k.black += p == 0;
            if (p != WHITE) continue;
            k.white++;
            if (x < k.left) k.left = x;
            if (y < k.top) k.top = y;
            if (x > k.right) k.right = x;
            if (y > k.bottom) k.bottom = y;
        }
    return k;
}

static const char k_facing[] = "Facing: 0.00 1.00 0.00";

static void draw_state(canvas_t* c, int state, int screen_h) {
    switch (state) {
    case 1:
        SetTextColor(c->dc, RGB(255, 255, 255));
        SetBkMode(c->dc, TRANSPARENT);
        break;
    case 2:
        SetTextColor(c->dc, RGB(200, 20, 20));
        SetBkColor(c->dc, RGB(10, 200, 10));
        SetBkMode(c->dc, OPAQUE);
        SetTextAlign(c->dc, TA_RIGHT | TA_BASELINE | TA_UPDATECP);
        SelectObject(c->dc, GetStockObject(ANSI_VAR_FONT));
        break;
    default:
        break;
    }
    loc_text_draw(c->dc, 0, 30, k_facing, (int)strlen(k_facing), screen_h);
}

static void test_loc_pixels(void) {
    canvas_t a, b;
    ink_t k;
    unsigned* reference;
    DWORD gdi_first = 0, gdi_after;
    static const int k_states[] = { 1, 2 };
    if (!canvas_open(&a)) {
        CHECK(0, "a memory bitmap could not be created");
        return;
    }
    draw_state(&a, 0, 1440);
    k = ink_of(&a);
    CHECK(k.white > 300 && k.white < 6000, "LOC's text is white pixels, not a filled box (%d white)", k.white);
    CHECK(k.black > 100, "with a dark shadow behind it (%d black)", k.black);
    CHECK(k.scene > CANVAS_W * CANVAS_H - 12000, "the background stays the scene's: no white or black box behind the text (%d of %d untouched)", k.scene,
          CANVAS_W * CANVAS_H);
    CHECK(k.left >= 12 && k.top >= 12 + 46 && k.right < CANVAS_W, "the second line sits one pitch below the margin (%d,%d-%d,%d)", k.left, k.top, k.right,
          k.bottom);
    CHECK(k.bottom - k.top >= 30 && k.bottom - k.top <= 46, "a 42 px font: F to g spans %d rows", k.bottom - k.top);
    reference = (unsigned*)malloc(sizeof(unsigned) * CANVAS_W * CANVAS_H);
    if (!reference) return;
    memcpy(reference, a.bits, sizeof(unsigned) * CANVAS_W * CANVAS_H);
    for (size_t s = 0; s < sizeof k_states / sizeof k_states[0]; s++) {
        canvas_t c;
        COLORREF color;
        int mode;
        UINT align;
        HGDIOBJ font;
        if (!canvas_open(&c)) continue;
        draw_state(&c, k_states[s], 1440);
        CHECK(memcmp(reference, c.bits, sizeof(unsigned) * CANVAS_W * CANVAS_H) == 0,
              "the same pixels whatever the DC's colours, mode, alignment and font were (state %d)", k_states[s]);
        color = GetTextColor(c.dc);
        mode = GetBkMode(c.dc);
        align = GetTextAlign(c.dc);
        font = GetCurrentObject(c.dc, OBJ_FONT);
        CHECK(font == (k_states[s] == 2 ? GetStockObject(ANSI_VAR_FONT) : font) &&
                  (k_states[s] == 1 ? color == RGB(255, 255, 255) && mode == TRANSPARENT && align == 0
                                    : color == RGB(200, 20, 20) && mode == OPAQUE && align == (TA_RIGHT | TA_BASELINE | TA_UPDATECP)),
              "and the DC's own state is handed back (state %d: colour %06lX, mode %d, align %u)", k_states[s], (unsigned long)color, mode, align);
        canvas_close(&c);
    }
    canvas_close(&a);
    if (canvas_open(&b)) {
        draw_state(&b, 0, 1440);
        CHECK(memcmp(reference, b.bits, sizeof(unsigned) * CANVAS_W * CANVAS_H) == 0,
              "a device context recreated after a surface loss draws the same pixels");
        gdi_first = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        for (int i = 0; i < 200; i++) draw_state(&b, 1, 1440);
        gdi_after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        CHECK(gdi_first == gdi_after, "repeated draws leave no GDI object behind (%lu -> %lu)", (unsigned long)gdi_first, (unsigned long)gdi_after);
        draw_state(&b, 1, 1080);
        draw_state(&b, 1, 1440);
        gdi_after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        CHECK(gdi_first == gdi_after, "and a changed screen height replaces the cached font (%lu -> %lu)", (unsigned long)gdi_first, (unsigned long)gdi_after);
        loc_text_release();
        gdi_after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        CHECK(gdi_after + 1 == gdi_first, "releasing frees the one cached font (%lu -> %lu)", (unsigned long)gdi_first, (unsigned long)gdi_after);
        canvas_close(&b);
    }
    free(reference);
    if (canvas_open(&a)) {
        draw_state(&a, 0, 480);
        k = ink_of(&a);
        CHECK(k.white > 20 && k.white < 1500 && k.scene > CANVAS_W * CANVAS_H - 2500 && k.left <= 4 && k.top >= 30,
              "at 480 lines it is the game's own font and place, white on a transparent background (%d white, %d untouched, at %d,%d)", k.white, k.scene,
              k.left, k.top);
        canvas_close(&a);
    }
}
#endif

int main(void) {
    test_console_chord_routing();
    test_level_select_chord_routing();
    test_argument_rules();
    test_scene_listing();
    test_all_profiles();
    test_host_sources();
    test_no_second_parser();
    test_console_wiring();
#ifdef _WIN32
    test_loc_pixels();
#endif
    printf("original_cheats_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
