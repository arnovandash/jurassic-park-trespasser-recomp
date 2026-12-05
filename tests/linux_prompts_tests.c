/* The prompts in the game's text overlay on the 64-bit host (tutorial_prompts.c over linux_prompts.c): the controls card and
 * its hint added to the game's overlay and drawn through its TextOutA at every raster size, translated, and the glyphs inside
 * the game's own prompt lines. Headless. */
#include <stdlib.h>
#include <string.h>

#include "active_profile.h"
#include "guest_abi.h"
#include "jpt_game_version.h"
#include "jpt_l10n.h"
#include "jpt_prompt_text.h"
#include "jpt_tr.h"
#include "l10n_assets.h"
#include "linux_fake_text.h"
#include "linux_gdi32.h"
#include "linux_prompts.h"
#include "linux_text.h"
#include "linux_win32_harness.h"
#include "overlay_text.h"
#include "tutorial_prompts.h"

#define KEYMAP_VA GVA(0x0066AE78)
#define CARD_LINES_MIN 9

static void keymap_default(void) {
    jpt_key_binding_t map[JPT_KEYMAP_COUNT];
    jpt_keymap_default(map);
    for (int i = 0; i < JPT_KEYMAP_COUNT; i++) {
        MEM32(KEYMAP_VA + 8u * (uint32_t)i) = map[i].vk;
        MEM32(KEYMAP_VA + 8u * (uint32_t)i + 4) = map[i].command;
    }
}

static unsigned lit(const uint32_t* px, int w, int h) {
    unsigned n = 0;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) n += (px[i] & 0xFFFFFFu) != 0;
    return n;
}

static unsigned coloured(const uint32_t* px, int w, int h) {
    unsigned n = 0;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        const uint32_t r = (px[i] >> 16) & 255, g = (px[i] >> 8) & 255, b = px[i] & 255;
        n += r != g || g != b;
    }
    return n;
}

/* The shown card drawn into a w x h raster; its picture's hash. */
static uint32_t draw_card(int w, int h, const char* label) {
    fake_draw_t d;
    const unsigned before = lx_prompts_glyphs_drawn();
    const uint32_t* px = fake_text_draw(OVERLAY_CARD_CATEGORY, &d);
    CHECK(px != NULL, "%s %dx%d: the card is in the game's overlay", label, w, h);
    if (!px) return 0;
    CHECK(d.lines >= CARD_LINES_MIN, "%s %dx%d: the card's title and rows are laid out (%d lines)", label, w, h, d.lines);
    CHECK(d.min_x >= 0 && d.min_y >= 0 && d.max_x < w && d.max_y < h, "%s %dx%d: inside the raster (%d,%d-%d,%d)", label, w, h,
          d.min_x, d.min_y, d.max_x, d.max_y);
    CHECK(lx_prompts_glyphs_drawn() - before > 8, "%s %dx%d: key glyphs in its rows (%u)", label, w, h, lx_prompts_glyphs_drawn() - before);
    CHECK(lit(px, w, h) > (unsigned)(w * h / 200), "%s %dx%d: text and glyphs are drawn (%u pixels)", label, w, h, lit(px, w, h));
    return fnv((const uint8_t*)px, (size_t)w * (size_t)h * 4u);
}

static void close_card(void) {
    tutorial_prompts_hide_card();
    fake_text_tick(0.01f);
    CHECK(!tutorial_prompts_card_shown(), "the card closes");
}

static void test_card_sizes(void) {
    static const int sizes[][2] = { { 640, 480 }, { 1280, 720 }, { 1920, 1080 }, { 3840, 2160 }, { 1000, 1500 } };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        const int w = sizes[i][0], h = sizes[i][1];
        fake_text_raster(w, h);
        CHECK(!tutorial_prompts_card_shown(), "%dx%d: no card to begin with", w, h);
        tutorial_prompts_show_card();
        CHECK(tutorial_prompts_card_shown() && fake_text_count(OVERLAY_CARD_CATEGORY) == 1, "%dx%d: the card is shown", w, h);
        tutorial_prompts_show_card();
        CHECK(fake_text_count(OVERLAY_CARD_CATEGORY) == 1, "%dx%d: and never added twice", w, h);
        draw_card(w, h, "English");
        close_card();
    }
}

static void test_hint(void) {
    int card = 0, text = 0;
    fake_text_raster(640, 480);
    CHECK(tutorial_prompts_hint() == 1 && fake_text_count(OVERLAY_HINT_CATEGORY) == 1, "the hint is added to the game's overlay");
    CHECK(tutorial_prompts_hint() == 0, "and refused while it is up");
    tutorial_prompts_overlay_state(&card, &text);
    CHECK(!card && text, "the HUD sees a host prompt, not the card (%d, %d)", card, text);
    {
        const uint32_t* px = fake_text_draw(OVERLAY_HINT_CATEGORY, NULL);
        CHECK(px && lit(px, 640, 480) > 40, "the hint is drawn");
    }
    tutorial_prompts_show_card();
    fake_text_tick(0.01f);
    CHECK(fake_text_count(OVERLAY_HINT_CATEGORY) == 0 && tutorial_prompts_card_shown(), "the card takes the hint's place");
    CHECK(tutorial_prompts_hint() == 1 && fake_text_count(OVERLAY_HINT_CATEGORY) == 0, "and no hint is added over it");
    close_card();
}

static uint32_t card_in(const char* language, int codepage) {
    const char* data = NULL;
    size_t size = 0;
    uint32_t hash;
    CHECK(l10n_asset(language, "interface", &data, &size) && size > 100, "the %s interface text is embedded", language);
    if (!data) return 0;
    lx_prompts_reset();
    jpt_tr_load(data, size, codepage);
    jpt_l10n_set_display_codepage(codepage == 1251 ? 1251 : 0);
    lx_text_set_codepage(codepage);
    lx_prompts_install();
    fake_text_raster(1280, 720);
    tutorial_prompts_show_card();
    hash = draw_card(1280, 720, language);
    close_card();
    jpt_tr_reset();
    jpt_l10n_set_display_codepage(0);
    lx_text_set_codepage(1252);
    lx_prompts_reset();
    lx_prompts_install();
    return hash;
}

static void test_translations(void) {
    uint32_t english, russian, french;
    fake_text_raster(1280, 720);
    tutorial_prompts_show_card();
    english = draw_card(1280, 720, "English");
    close_card();
    russian = card_in("ru", 1251);
    french = card_in("fr", 1252);
    CHECK(russian != english, "the Russian card is not the English one: the card is drawn in Russian");
    CHECK(french != english && french != russian, "the French card differs from the English and the Russian ones");
}

static unsigned glyphs_of(const char* line, unsigned* colour) {
    const unsigned before = lx_prompts_glyphs_drawn();
    const uint32_t* px;
    CHECK(fake_text_add(line, 0) != 0, "an entry of the game's own");
    px = fake_text_draw(0, NULL);
    CHECK(px && lit(px, 640, 480) > 40, "\"%s\" is drawn", line);
    if (colour) *colour = px ? coloured(px, 640, 480) : 0;
    fake_text_tick(30.0f);
    return lx_prompts_glyphs_drawn() - before;
}

static void test_inline_glyphs(void) {
    unsigned colour = 0;
    fake_text_raster(640, 480);
    CHECK(glyphs_of("Press 'Q' to jump.", NULL) == 1, "one keycap inside the game's line, drawn on the colour pass only");
    CHECK(glyphs_of("Press 'Q' to jump, and 'Z' to crouch.", NULL) == 2, "two keycaps");
    CHECK(glyphs_of("...hold the left mouse button, and move the mouse.", &colour) >= 1 && colour > 0, "a mouse glyph with its lit button");
    CHECK(glyphs_of("To move your arm...", NULL) == 0, "a line without prompts is left to the game");
    CHECK(glyphs_of("Press 'Q' to jump.", NULL) == 1, "the cached layout draws the same again");
    fake_text_raster(1920, 1080);
    CHECK(glyphs_of("Press 'Q' to jump.", NULL) == 1, "a new screen size lays the prompt out again");
}

static void test_reset(void) {
    fake_text_raster(640, 480);
    lx_prompts_reset();
    CHECK(glyphs_of("Press 'Q' to jump.", NULL) == 0, "without the TextOutA hook no glyph is drawn");
    lx_prompts_install();
    CHECK(glyphs_of("Press 'Q' to jump.", NULL) == 1, "and with it again");
}

int main(void) {
    char error[256];
    const jpt_game_version_t* v;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!harness_start()) return 2;
    v = jpt_game_version_by_id("en-116");
    if (!v || !jpt_profile_activate(v, error, sizeof error)) {
        printf("no profile: %s\n", error);
        return 2;
    }
    if (!fake_text_start(640, 480)) {
        printf("cannot place the fake text overlay\n");
        return 2;
    }
    keymap_default();
    lx_prompts_install();
    test_card_sizes();
    test_hint();
    test_translations();
    test_inline_glyphs();
    test_reset();
    lx_prompts_reset();
    fake_text_stop();
    jpt_profile_reset();
    harness_stop();
    printf("linux_prompts_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
