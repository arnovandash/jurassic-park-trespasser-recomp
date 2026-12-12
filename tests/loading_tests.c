/* Headless checks of the HD loading screen: the retail inventory and the game's choice of picture, the layout on every
 * screen shape, what a progress step repaints, the painter's output, and HD art files (missing, corrupt, oversized).
 * With --dump, the loading screens of every level are written as .ppm pictures (the retail art when it is installed). */
#include "frontend_art.h"
#include "frontend_assets.h"
#include "host_policy.h"
#include "loading_layout.h"
#include "save_preview.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int* g_checks;
static int* g_failures;

#define CHECK(cond, ...)                                                                                                \
    do {                                                                                                                \
        (*g_checks)++;                                                                                                  \
        if (!(cond)) {                                                                                                  \
            (*g_failures)++;                                                                                            \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                 \
            printf(__VA_ARGS__);                                                                                        \
            printf("\n");                                                                                               \
        }                                                                                                               \
    } while (0)

typedef struct {
    const char* aspect;
    int w, h;
} screen_t;

static const screen_t k_screens[] = {
    { "4:3", 1024, 768 },   { "4:3", 2560, 1920 },  { "16:9", 1280, 720 },   { "16:9", 1920, 1080 },
    { "16:9", 2560, 1440 }, { "16:9", 3840, 2160 }, { "16:10", 1920, 1200 }, { "16:10", 2560, 1600 },
    { "21:9", 2560, 1080 }, { "21:9", 3440, 1440 }, { "32:9", 3840, 1080 },  { "32:9", 5120, 1440 },
    { "5:4", 1280, 1024 },  { "4:3", 800, 600 },
};
#define SCREEN_COUNT (int)(sizeof k_screens / sizeof k_screens[0])

static uint16_t g_art[480][640];

static uint16_t rgb565(int r, int g, int b) { return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }

/* A level picture: sky over a green slope, with a dithered gradient as the 1998 renders have. */
static void synthetic_art(void) {
    for (int y = 0; y < 480; y++)
        for (int x = 0; x < 640; x++) {
            int d = ((x ^ y) & 1) * 6;
            g_art[y][x] = y < 200 + x / 8 ? rgb565(70 + y / 4 + d, 150 + y / 6, 220) : rgb565(60 + d, 110 + x / 12, 40 + d);
        }
}

/* menu\li_*_0.tga: uncompressed 16-bit (ARGB1555), rows from the bottom. */
static int load_li_tga(const char* path, uint16_t* out) {
    unsigned char h[18];
    FILE* f = fopen(path, "rb");
    int ok = 0;
    if (!f) return 0;
    if (fread(h, 1, 18, f) == 18 && h[2] == 2 && h[16] == 16 && (h[12] | h[13] << 8) == 640 && (h[14] | h[15] << 8) == 480) {
        fseek(f, 18 + h[0], SEEK_SET);
        ok = 1;
        for (int y = 0; y < 480 && ok; y++) {
            uint16_t row[640];
            int to = (h[17] & 0x20) ? y : 479 - y;
            if (fread(row, 2, 640, f) != 640) ok = 0;
            for (int x = 0; ok && x < 640; x++) {
                uint16_t v = row[x];
                out[to * 640 + x] = (uint16_t)(((v >> 10) & 31) << 11 | ((v >> 5) & 31) << 6 | (v & 31));
            }
        }
    }
    fclose(f);
    return ok;
}

static void test_inventory(void) {
    const char* scenes[LD_TABLE_ROWS];
    char slot[LD_SLOT_BYTES];
    static const char* const k_levels[][2] = { { "BE.SCN", "li_be" },  { "be.scn", "li_be" },   { "Jr.Scn", "li_jr" },
                                               { "pv.scn", "li_pv" },  { "ij.scn", "li_ij" },   { "it.scn", "li_it" },
                                               { "lab.scn", "li_lab" }, { "as.scn", "li_a1" },  { "as2.scn", "li_a2" },
                                               { "sum.scn", "li_sum" }, { "TestScene.scn", "li_other" },
                                               { "TestScnNght.scn", "li_other" }, { "", "li_other" },
                                               { "data\\be.scn", "li_other" }, { "as2", "li_other" } };
    for (int i = 0; i < LD_TABLE_ROWS; i++) scenes[i] = ld_retail_table[i].scene;
    CHECK(LD_TABLE_ROWS == 10 && !ld_retail_table[LD_TABLE_ROWS - 1].scene[0], "ten rows, the last one the catch-all");
    for (int i = 0; i < (int)(sizeof k_levels / sizeof k_levels[0]); i++) {
        int row = ld_select(k_levels[i][0], scenes, LD_TABLE_ROWS);
        CHECK(row >= 0 && ld_slot_name(ld_retail_table[row].image, slot, sizeof slot) && !strcmp(slot, k_levels[i][1]),
              "scene \"%s\" shows %s, got %s", k_levels[i][0], k_levels[i][1], row >= 0 ? slot : "nothing");
    }
    CHECK(ld_select(NULL, scenes, LD_TABLE_ROWS) == LD_TABLE_ROWS - 1, "no scene name shows the catch-all");
    CHECK(ld_select("be.scn", scenes, 0) == -1, "an empty table selects nothing");
    CHECK(ld_slot_name("li_be", slot, sizeof slot) && !strcmp(slot, "li_be"), "a plain name is its own slot");
    CHECK(ld_slot_name("..\\..\\li_be", slot, sizeof slot) && !strcmp(slot, "li_be"), "only the file name makes the slot");
    CHECK(!ld_slot_name("menu\\li_be.tga", slot, sizeof slot) && !slot[0], "a name with a dot is no slot");
    CHECK(!ld_slot_name("menu\\", slot, sizeof slot), "an empty name is no slot");
    CHECK(!ld_slot_name("menu\\li_a_very_long_slot_name_for_this", slot, 16), "a name longer than the slot is refused");
    CHECK(!ld_slot_name(NULL, slot, sizeof slot), "no image, no slot");
#ifdef JPT_SOURCE_DIR
    {
        char path[MAX_PATH];
        FILE* f;
        snprintf(path, sizeof path, "%s/game/trespass.exe", JPT_SOURCE_DIR);
        f = fopen(path, "rb");
        if (f) {
            /* the retail .data (0x0065D000) is stored at file offset 0x0025D000 */
            static const long k_table_file = 0x006610D0L - 0x0065D000L + 0x0025D000L;
            char row[0x28];
            int same = 1;
            fseek(f, k_table_file, SEEK_SET);
            for (int i = 0; i < LD_TABLE_ROWS && same; i++)
                same = fread(row, 1, sizeof row, f) == sizeof row && !strcmp(row, ld_retail_table[i].scene) &&
                       !strcmp(row + 0x14, ld_retail_table[i].image);
            fclose(f);
            CHECK(same, "the host's table is the retail executable's table at 0x006610D0");
        }
        for (int i = 0; i < LD_TABLE_ROWS; i++) {
            static uint16_t art[480 * 640];
            snprintf(path, sizeof path, "%s/game/data/%s_0.tga", JPT_SOURCE_DIR, ld_retail_table[i].image);
            for (char* c = path; *c; c++)
                if (*c == '\\') *c = '/';
            if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
            CHECK(load_li_tga(path, art), "%s is a 640x480 16-bit picture", path);
        }
    }
#endif
}

#define FRAME_W 274
#define FRAME_H 24

typedef struct {
    fe_rect_t bar, frame, caption;
} retail_row_t;

/* menu\loader.ddf: a 320x200 window centred in the 640x480 picture, so its origin is (160, 140) in the picture. */
static const retail_row_t k_retail[2] = {
    { { 189, 221, 448, 224 }, { 183, 207, 457, 231 }, { 160, 185, 480, 200 } },
    { { 189, 256, 448, 259 }, { 183, 250, 457, 274 }, { 160, 235, 480, 250 } },
};

static uint16_t g_frame[2][FRAME_W * FRAME_H];
static int g_retail_frames, g_retail_art;
static uint16_t g_retail_picture[480 * 640];

static void synthetic_frames(void) {
    for (int i = 0; i < 2; i++)
        for (int y = 0; y < FRAME_H; y++)
            for (int x = 0; x < FRAME_W; x++) {
                int edge = x < 3 || y < 3 || x >= FRAME_W - 3 || y >= FRAME_H - 3, corner = x + y < 4;
                g_frame[i][y * FRAME_W + x] = corner ? rgb565(255, 0, 255) : edge ? rgb565(150, 150, 160) : rgb565(30, 28, 26);
            }
}

static int load_progress_bar(const char* path, uint16_t* out) {
    FILE* f = fopen(path, "rb");
    unsigned char* data = NULL;
    uint32_t* bgra = NULL;
    long size;
    int w = 0, h = 0, ok = 0;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = size > 0 ? (unsigned char*)malloc((size_t)size) : NULL;
    if (data && fread(data, 1, (size_t)size, f) == (size_t)size && fa_tga_decode(data, (size_t)size, &bgra, &w, &h) &&
        w == FRAME_W && h == FRAME_H) {
        for (int i = 0; i < FRAME_W * FRAME_H; i++)
            out[i] = rgb565((int)((bgra[i] >> 16) & 255), (int)((bgra[i] >> 8) & 255), (int)(bgra[i] & 255));
        ok = 1;
    }
    free(bgra);
    free(data);
    fclose(f);
    return ok;
}

static void load_retail_resources(void) {
    g_retail_frames = g_retail_art = 0;
#ifdef JPT_SOURCE_DIR
    {
        char path[MAX_PATH];
        int ok = 1;
        for (int i = 0; i < 2; i++) {
            snprintf(path, sizeof path, "%s/game/data/menu/ProgressBar%d.tga", JPT_SOURCE_DIR, i + 1);
            ok &= load_progress_bar(path, g_frame[i]);
        }
        g_retail_frames = ok;
        snprintf(path, sizeof path, "%s/game/data/menu/li_be_0.tga", JPT_SOURCE_DIR);
        g_retail_art = load_li_tga(path, g_retail_picture);
    }
#endif
    if (!g_retail_frames) synthetic_frames();
    if (!g_retail_art) memcpy(g_retail_picture, g_art, sizeof g_retail_picture);
}

/* loader.ddf read the way the game does: the window's centre is the picture's centre. */
static int parse_loader_ddf(const char* path, retail_row_t rows[2], int* points, int* weight, int* dt) {
    FILE* f = fopen(path, "rb");
    char line[256];
    int bg_w = 0, bg_h = 0, texts = 0, statics = 0, bars = 0, ox, oy, a, b, c, d, id;
    if (!f) return 0;
    *points = *weight = *dt = 0;
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (sscanf(p, "BACKGROUND %*d %*d %d %d", &bg_w, &bg_h) == 2) continue;
        if (sscanf(p, "UICTRL \"textbox\" %*d %*d %d %d %d %d %d", &id, &a, &b, &c, &d) == 5 && texts < 2) {
            rows[texts].caption = fe_rect(a, b, c, d);
            texts++;
        } else if (sscanf(p, "UICTRL \"static\" %*d %*d %d %d %d", &id, &a, &b) == 3 && statics < 2) {
            rows[statics].frame = fe_rect(a, b, a + FRAME_W, b + FRAME_H);
            statics++;
        } else if (sscanf(p, "UICTRL \"progress\" %*d %*d %d %d %d %d %d", &id, &a, &b, &c, &d) == 5 && bars < 2) {
            rows[bars].bar = fe_rect(a, b, c, d);
            bars++;
        } else if (strstr(p, "; Point Size")) {
            sscanf(p, "%d", points);
        } else if (strstr(p, "; Weight")) {
            sscanf(p, "%d", weight);
        } else if (strstr(p, "; DT Flags")) {
            sscanf(p, "%x", (unsigned*)dt);
        }
    }
    fclose(f);
    ox = (FE_CANVAS_W - bg_w) / 2;
    oy = (FE_CANVAS_H - bg_h) / 2;
    for (int i = 0; i < 2; i++) {
        rows[i].bar = fe_rect(rows[i].bar.left + ox, rows[i].bar.top + oy, rows[i].bar.right + ox, rows[i].bar.bottom + oy);
        rows[i].frame = fe_rect(rows[i].frame.left + ox, rows[i].frame.top + oy, rows[i].frame.right + ox, rows[i].frame.bottom + oy);
        rows[i].caption = fe_rect(rows[i].caption.left + ox, rows[i].caption.top + oy, rows[i].caption.right + ox, rows[i].caption.bottom + oy);
    }
    return bg_w == 320 && bg_h == 200 && texts == 2 && statics == 2 && bars == 2;
}

static void test_retail_resources(void) {
#ifdef JPT_SOURCE_DIR
    char path[MAX_PATH];
    retail_row_t rows[2];
    int points, weight, dt;
    snprintf(path, sizeof path, "%s/game/data/menu/loader.ddf", JPT_SOURCE_DIR);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
        printf("loader.ddf not installed: the retail composition check is skipped\n");
        return;
    }
    CHECK(parse_loader_ddf(path, rows, &points, &weight, &dt), "loader.ddf is the 320x200 window of two captions, frames and bars");
    for (int i = 0; i < 2; i++)
        CHECK(fe_rect_equal(rows[i].bar, k_retail[i].bar) && fe_rect_equal(rows[i].frame, k_retail[i].frame) &&
                  fe_rect_equal(rows[i].caption, k_retail[i].caption),
              "row %d of loader.ddf is where the host's composition puts it", i);
    CHECK(points == 14 && weight == 500 && dt == 0x21, "the captions are 14 point, weight 500, DrawText 0x21 (%d %d %X)", points,
          weight, dt);
    CHECK(g_retail_frames, "ProgressBar1.tga and ProgressBar2.tga are 274x24 pictures");
#endif
}

static fe_rect_t screen_rect(const ld_layout_t* l, fe_rect_t r) { return fe_view_rect(&l->view, r); }

static int inside(fe_rect_t outer, fe_rect_t r) {
    return r.left >= outer.left && r.top >= outer.top && r.right <= outer.right && r.bottom <= outer.bottom && !fe_rect_empty(r);
}

static void test_layout(void) {
    for (int k = 0; k < SCREEN_COUNT; k++) {
        const screen_t* s = &k_screens[k];
        fe_rect_t all = fe_rect(0, 0, s->w, s->h);
        ld_layout_t l;
        fe_rect_t art, message;
        double ratio;
        ld_layout_make(&l, s->w, s->h);
        art = screen_rect(&l, l.art);
        message = screen_rect(&l, l.message);
        ratio = (double)(art.right - art.left) / (art.bottom - art.top);
        CHECK(inside(all, art), "%s %dx%d: the picture is on the screen", s->aspect, s->w, s->h);
        CHECK(fabs(ratio - 4.0 / 3.0) < 0.01, "%s %dx%d: the picture keeps 4:3 (%.4f)", s->aspect, s->w, s->h, ratio);
        CHECK(abs((art.left + art.right) - s->w) <= 2 && abs((art.top + art.bottom) - s->h) <= 2, "%s %dx%d: the picture is centred",
              s->aspect, s->w, s->h);
        CHECK((s->w * 3 >= s->h * 4 ? (art.bottom - art.top) >= s->h * 0.9 : (art.right - art.left) >= s->w * 0.9),
              "%s %dx%d: the picture fills the screen's shorter side (%dx%d)", s->aspect, s->w, s->h, art.right - art.left,
              art.bottom - art.top);
        CHECK(inside(art, message), "%s %dx%d: the message stays on the picture", s->aspect, s->w, s->h);
        for (int i = 0; i < 2; i++) {
            ld_gauge_t g;
            fe_rect_t bar, frame, caption;
            memset(&g, 0, sizeof g);
            g.bar = k_retail[i].bar;
            bar = screen_rect(&l, g.bar);
            frame = screen_rect(&l, k_retail[i].frame);
            caption = screen_rect(&l, k_retail[i].caption);
            CHECK(inside(art, frame) && inside(frame, bar) && inside(art, caption), "%s %dx%d: gauge %d stays on the picture", s->aspect,
                  s->w, s->h, i);
            CHECK(ld_fill_right(&l, &g, 0.0f) < ld_fill_right(&l, &g, 0.5f) && ld_fill_right(&l, &g, 0.5f) < ld_fill_right(&l, &g, 1.0f) &&
                      ld_fill_right(&l, &g, 2.0f) == ld_fill_right(&l, &g, 1.0f) &&
                      ld_fill_right(&l, &g, -1.0f) == ld_fill_right(&l, &g, 0.0f) &&
                      ld_fill_right(&l, &g, NAN) == ld_fill_right(&l, &g, 0.0f),
                  "fills grow with progress and stay inside the bar");
            CHECK(ld_fill_right(&l, &g, 1.0f) == bar.right && inside(all, ld_gauge_pixels(&l, &g)), "a full bar ends at its rectangle");
        }
    }
}

static ld_text_t retail_text(fe_rect_t rect) {
    ld_text_t t;
    memset(&t, 0, sizeof t);
    t.rect = rect;
    t.points = 14;
    t.weight = 500;
    t.flags = FE_TEXT_CENTER;
    t.shadow_offset = 1;
    return t;
}

static ld_scene_t loader_scene(int w, int h, float a, float b) {
    static const char* const k_captions[2] = { "World Initialization", "Level File Copy" };
    ld_scene_t s;
    memset(&s, 0, sizeof s);
    s.kind = LD_SCENE_LOADER;
    s.screen_w = w;
    s.screen_h = h;
    s.art565 = g_retail_picture;
    s.art_w = 640;
    s.art_h = 480;
    s.art_pitch = 640;
    s.art_key = 0xA11;
    s.gauge_count = 2;
    for (int i = 0; i < 2; i++) {
        ld_gauge_t* g = &s.gauges[i];
        strcpy(g->caption, k_captions[i]);
        g->fraction = i ? b : a;
        g->color = 0xFF4000;
        g->text_color = 0xFFFFFF;
        g->bar = k_retail[i].bar;
        g->text = retail_text(k_retail[i].caption);
        g->frame = k_retail[i].frame;
        g->frame_bits = g_frame[i];
        g->frame_w = FRAME_W;
        g->frame_h = FRAME_H;
        g->frame_pitch = FRAME_W;
        g->frame_keyed = 1;
        g->frame_key = g_frame[i][0];
        g->frame_hash = 0xF00u + (uint32_t)i;
    }
    return s;
}

static void test_diff(void) {
    ld_layout_t l;
    ld_scene_t a = loader_scene(2560, 1440, 0.30f, 0.0f), b = a;
    fe_rect_t dirty;
    ld_layout_make(&l, 2560, 1440);
    CHECK(ld_scene_diff(NULL, &a, &l, &dirty) == LD_DIFF_ALL, "the first draw paints everything");
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_SAME && fe_rect_empty(dirty), "an unchanged draw paints nothing");
    b.gauges[0].fraction = 0.30001f;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_SAME, "a step that moves no pixel paints nothing");
    b.gauges[0].fraction = 0.31f;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_GAUGES && fe_rect_equal(dirty, ld_gauge_pixels(&l, &b.gauges[0])),
          "a progress step repaints its own bar only");
    b.gauges[1].fraction = 0.5f;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_GAUGES &&
              fe_rect_equal(dirty, fe_rect_union(ld_gauge_pixels(&l, &b.gauges[0]), ld_gauge_pixels(&l, &b.gauges[1]))),
          "two steps repaint both bars");
    b = a;
    strcpy(b.gauges[1].caption, "Something else");
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "a new caption repaints everything");
    b = a;
    b.gauges[0].frame_hash++;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "another frame picture repaints everything");
    b = a;
    b.gauges[0].bar.right++;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "a bar that moved repaints everything");
    b = a;
    b.art_key = 7;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "another picture repaints everything");
    b = a;
    b.screen_w = 1920;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "another screen size repaints everything");
    b = a;
    b.kind = LD_SCENE_MESSAGE;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "the message before a load and the loader are different screens");
    b = a;
    b.gauge_count = 1;
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "a bar less repaints everything");
    b = a;
    b.note_count = 1;
    strcpy(b.notes[0], "Please Wait");
    b.note_text[0] = retail_text(fe_rect(160, 155, 480, 180));
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "a new line of text repaints everything");
    a = b;
    strcpy(b.notes[0], "Please wait");
    CHECK(ld_scene_diff(&a, &b, &l, &dirty) == LD_DIFF_ALL, "a changed line of text repaints everything");
}

static uint32_t* surface(int w, int h, uint32_t fill);

static void rgb_of(uint32_t v, int* r, int* g, int* b) {
    *r = (int)((v >> 16) & 255);
    *g = (int)((v >> 8) & 255);
    *b = (int)(v & 255);
}

static void rgb_of_565(uint16_t t, int* r, int* g, int* b) {
    *r = ((t >> 11) & 31) * 255 / 31;
    *g = ((t >> 5) & 63) * 255 / 63;
    *b = (t & 31) * 255 / 31;
}

static int near_rgb(uint32_t v, int r, int g, int b, int tolerance) {
    int vr, vg, vb;
    rgb_of(v, &vr, &vg, &vb);
    return abs(vr - r) <= tolerance && abs(vg - g) <= tolerance && abs(vb - b) <= tolerance;
}

/* The source picture around a texel, as the filtered one may show it. */
static void art_around(const uint16_t* art, int sx, int sy, int* r, int* g, int* b) {
    int sum[3] = { 0, 0, 0 };
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            int x = sx + i < 0 ? 0 : sx + i > 639 ? 639 : sx + i, y = sy + j < 0 ? 0 : sy + j > 479 ? 479 : sy + j, tr, tg, tb;
            rgb_of_565(art[y * 640 + x], &tr, &tg, &tb);
            sum[0] += tr;
            sum[1] += tg;
            sum[2] += tb;
        }
    *r = sum[0] / 9;
    *g = sum[1] / 9;
    *b = sum[2] / 9;
}

static int picture_matches(const uint32_t* px, int w, const ld_layout_t* l, const uint16_t* art, fe_rect_t canvas, long* sampled) {
    long good = 0;
    *sampled = 0;
    for (int cy = canvas.top; cy < canvas.bottom; cy += 7)
        for (int cx = canvas.left; cx < canvas.right; cx += 7) {
            int x = (int)floor(fe_view_x(&l->view, cx + 0.5)), y = (int)floor(fe_view_y(&l->view, cy + 0.5)), r, g, b;
            art_around(art, cx, cy, &r, &g, &b);
            (*sampled)++;
            good += near_rgb(px[(long)y * w + x], r, g, b, 48);
        }
    return (int)good;
}

/* A frame texel whose neighbours are alike, so filtering at any size leaves its colour. */
static int flat_texel(const uint16_t* bits, int x, int y) {
    int r, g, b;
    rgb_of_565(bits[y * FRAME_W + x], &r, &g, &b);
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            int nr, ng, nb;
            rgb_of_565(bits[(y + j) * FRAME_W + x + i], &nr, &ng, &nb);
            if (abs(nr - r) > 24 || abs(ng - g) > 24 || abs(nb - b) > 24) return 0;
        }
    return 1;
}

static void check_composition(fe_painter_t* p, int w, int h) {
    const float k_fill[2] = { 0.5f, 0.25f };
    ld_scene_t s = loader_scene(w, h, k_fill[0], k_fill[1]), bare, silent;
    ld_layout_t l;
    uint32_t *px = surface(w, h, 0x12345678u), *without = surface(w, h, 0x12345678u), *quiet = surface(w, h, 0x12345678u);
    fe_rect_t art, allowed[8];
    int allowed_count = 0;
    long sampled, good, stray = 0;
    if (!px || !without || !quiet) {
        free(px);
        free(without);
        free(quiet);
        return;
    }
    bare = s;
    bare.gauge_count = 0;
    silent = s;
    for (int i = 0; i < 2; i++) silent.gauges[i].caption[0] = 0;
    ld_layout_scene(&l, &s);
    art = fe_view_rect(&l.view, l.art);
    CHECK(fe_paint_loading(p, &s, px, w, fe_rect(0, 0, w, h), 4) && fe_paint_loading(p, &bare, without, w, fe_rect(0, 0, w, h), 4) &&
              fe_paint_loading(p, &silent, quiet, w, fe_rect(0, 0, w, h), 4),
          "%dx%d: the composition is painted", w, h);

    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if ((x < art.left || x >= art.right || y < art.top || y >= art.bottom) && px[(long)y * w + x] != 0xFF000000u) stray++;
    CHECK(stray == 0, "%dx%d: outside the 4:3 picture the screen is plain black (%ld other pixels)", w, h, stray);

    good = picture_matches(px, w, &l, g_retail_picture, fe_rect(0, 0, 640, 140), &sampled);
    good += picture_matches(px, w, &l, g_retail_picture, fe_rect(0, 340, 640, 480), &stray);
    sampled += stray;
    stray = 0;
    CHECK(sampled > 0 && good * 100 >= sampled * 85, "%dx%d: the background is the level's picture, whole and unframed (%ld of %ld samples)", w,
          h, good, sampled);

    for (int i = 0; i < 2; i++) {
        fe_rect_t frame = screen_rect(&l, k_retail[i].frame), bar = screen_rect(&l, k_retail[i].bar), caption = screen_rect(&l, k_retail[i].caption);
        ld_gauge_t g = s.gauges[i];
        int right = ld_fill_right(&l, &g, k_fill[i]), exact = bar.left + (int)floor((bar.right - bar.left) * k_fill[i] + 0.5);
        long ink = 0, matched = 0, wanted = 0, white = 0, black = 0;
        int white_left = w, white_bottom = -1, black_left = w, black_bottom = -1;
        int top = h, bottom = -1, left = w, rightmost = -1, wrong_fill = 0, levels = 0;
        unsigned char seen[256];
        double scale = l.view.sy;
        memset(seen, 0, sizeof seen);
        allowed[allowed_count++] = fe_rect_inflate(frame, 2, 2);
        allowed[allowed_count++] = fe_rect_inflate(caption, 2, 2);

        CHECK(right == exact && right > bar.left && right < bar.right, "%dx%d: bar %d is filled to %d of %d..%d", w, h, i, right,
              bar.left, bar.right);
        for (int y = bar.top; y < bar.bottom; y++)
            for (int x = bar.left; x < right; x++) wrong_fill += !near_rgb(px[(long)y * w + x], 255, 64, 0, 1);
        CHECK(wrong_fill == 0, "%dx%d: bar %d's fill is the game's flat orange over its whole height (%d pixels differ)", w, h, i,
              wrong_fill);
        CHECK(!near_rgb(px[(long)(bar.top + bar.bottom) / 2 * w + right + 1], 255, 64, 0, 1) &&
                  !near_rgb(px[(long)(bar.top + bar.bottom) / 2 * w + bar.right - 1], 255, 64, 0, 1),
              "%dx%d: bar %d is empty beyond its progress", w, h, i);

        for (int y = frame.top; y < frame.bottom; y++)
            for (int x = frame.left; x < frame.right; x++) {
                int tx = (int)((x + 0.5 - frame.left) * FRAME_W / (frame.right - frame.left)), ty = (int)((y + 0.5 - frame.top) * FRAME_H / (frame.bottom - frame.top));
                int r, gg, b, bar_row = y >= bar.top - 2 * (int)scale - 1 && y < bar.bottom + 2 * (int)scale + 1;
                if (tx < 2 || ty < 2 || tx >= FRAME_W - 2 || ty >= FRAME_H - 2 || bar_row || !flat_texel(g_frame[i], tx, ty)) continue;
                if (g_frame[i][ty * FRAME_W + tx] == g_frame[i][0]) continue;
                rgb_of_565(g_frame[i][ty * FRAME_W + tx], &r, &gg, &b);
                wanted++;
                matched += near_rgb(px[(long)y * w + x], r, gg, b, 40);
            }
        CHECK(wanted > 200 && matched * 100 >= wanted * 95, "%dx%d: frame %d is ProgressBar%d.tga at its place (%ld of %ld flat texels)", w, h, i,
              i + 1, matched, wanted);

        for (int y = caption.top - 2; y < caption.bottom + 2; y++)
            for (int x = caption.left; x < caption.right; x++) {
                uint32_t a = px[(long)y * w + x], q = quiet[(long)y * w + x];
                if (a == q) continue;
                ink++;
                if (y < top) top = y;
                if (y > bottom) bottom = y;
                if (x < left) left = x;
                if (x > rightmost) rightmost = x;
                seen[(a >> 8) & 255] = 1;
                if (near_rgb(a, 255, 255, 255, 12)) {
                    white++;
                    if (x < white_left) white_left = x;
                    if (y > white_bottom) white_bottom = y;
                } else if (near_rgb(a, 0, 0, 0, 12)) {
                    black++;
                    if (x < black_left) black_left = x;
                    if (y > black_bottom) black_bottom = y;
                }
            }
        for (int v = 0; v < 256; v++) levels += seen[v];
        CHECK(ink > 0 && bottom - top + 1 >= (int)(14.0 * scale * 0.45) && bottom - top + 1 <= (int)(14.0 * scale * 1.35) + 3,
              "%dx%d: caption %d is lettering at the screen's resolution, not a scaled bitmap (%d rows of %.0f px type)", w, h, i,
              ink ? bottom - top + 1 : 0, 14.0 * scale);
        CHECK(ink > 0 && abs((left + rightmost) - (caption.left + caption.right)) <= (caption.right - caption.left) / 10,
              "%dx%d: caption %d is centred in its row", w, h, i);
        CHECK(white > 0 && black > 0 && black_left >= white_left && black_bottom >= white_bottom,
              "%dx%d: caption %d is white with a black shadow down and to the right (%ld white, %ld black pixels)", w, h, i, white,
              black);
        CHECK(h < 720 || levels >= 8, "%dx%d: caption %d is anti-aliased (%d levels)", w, h, i, levels);
    }

    stray = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int covered = 0;
            if (px[(long)y * w + x] == without[(long)y * w + x]) continue;
            for (int k = 0; k < allowed_count; k++) covered |= x >= allowed[k].left && x < allowed[k].right && y >= allowed[k].top && y < allowed[k].bottom;
            stray += !covered;
        }
    CHECK(stray == 0, "%dx%d: nothing but the captions, frames and bars is added to the picture (%ld stray pixels)", w, h, stray);
    CHECK(art.right - art.left > 0 && abs((art.right - art.left) * 3 - (art.bottom - art.top) * 4) <= 4,
          "%dx%d: the picture is not stretched (%dx%d)", w, h, art.right - art.left, art.bottom - art.top);
    free(px);
    free(without);
    free(quiet);
}

static void test_composition(void) {
    static const int k_sizes[][2] = { { 640, 480 }, { 854, 480 },  { 1280, 720 },  { 1920, 1080 },
                                      { 2560, 1440 }, { 3840, 2160 }, { 2560, 1920 }, { 3440, 1440 } };
    fe_painter_t* p = fe_painter_create();
    CHECK(p != NULL, "the painter cannot be created");
    for (int i = 0; p && i < (int)(sizeof k_sizes / sizeof k_sizes[0]); i++) check_composition(p, k_sizes[i][0], k_sizes[i][1]);
    fe_painter_destroy(p);
}

static uint32_t* surface(int w, int h, uint32_t fill) {
    uint32_t* p = (uint32_t*)malloc(sizeof(uint32_t) * (size_t)w * h);
    if (p)
        for (long i = 0; i < (long)w * h; i++) p[i] = fill;
    return p;
}

static void write_ppm(const char* dir, const char* name, int w, int h, const uint32_t* px) {
    char path[MAX_PATH];
    FILE* f;
    unsigned char* row = (unsigned char*)malloc((size_t)w * 3);
    snprintf(path, sizeof path, "%s\\%s_%dx%d.ppm", dir, name, w, h);
    f = fopen(path, "wb");
    if (!f || !row) {
        if (f) fclose(f);
        free(row);
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t v = px[(long)y * w + x], a = v >> 24, game = 70 * (255 - a) / 255;
            row[x * 3 + 0] = (unsigned char)(((v >> 16) & 255) + game);
            row[x * 3 + 1] = (unsigned char)(((v >> 8) & 255) + game);
            row[x * 3 + 2] = (unsigned char)((v & 255) + game);
        }
        fwrite(row, 1, (size_t)w * 3, f);
    }
    fclose(f);
    free(row);
    printf("wrote %s\n", path);
}

static double luma(uint32_t v) { return 0.30 * ((v >> 16) & 255) + 0.59 * ((v >> 8) & 255) + 0.11 * (v & 255); }

static void test_painter(void) {
    fe_painter_t* p = fe_painter_create();
    CHECK(p != NULL, "the painter cannot be created");
    if (!p) return;
    for (int k = 0; k < SCREEN_COUNT; k++) {
        const int w = k_screens[k].w, h = k_screens[k].h;
        ld_scene_t s = loader_scene(w, h, 0.42f, 0.0f), next;
        ld_layout_t l;
        uint32_t *full = surface(w, h, 0), *part = surface(w, h, 0), *mt = surface(w, h, 0);
        fe_rect_t dirty, art;
        long clear = 0, threads_diff = 0, step_diff = 0;
        if (!full || !part || !mt) {
            free(full);
            free(part);
            free(mt);
            continue;
        }
        CHECK(fe_paint_loading(p, &s, full, w, fe_rect(0, 0, w, h), 1), "%dx%d: paint failed", w, h);
        CHECK(fe_paint_loading(p, &s, mt, w, fe_rect(0, 0, w, h), 4), "%dx%d: threaded paint failed", w, h);
        for (long i = 0; i < (long)w * h; i++) {
            clear += (full[i] >> 24) != 255;
            threads_diff += mt[i] != full[i];
        }
        CHECK(clear == 0, "%s %dx%d: the loading screen leaves %ld pixels transparent", k_screens[k].aspect, w, h, clear);
        CHECK(threads_diff == 0, "%dx%d: threads change %ld pixels", w, h, threads_diff);
        memcpy(part, full, sizeof(uint32_t) * (size_t)w * h);
        next = s;
        next.gauges[0].fraction = 0.77f;
        next.gauges[1].fraction = 0.25f;
        ld_layout_make(&l, w, h);
        CHECK(ld_scene_diff(&s, &next, &l, &dirty) == LD_DIFF_GAUGES, "%dx%d: a progress step is a gauge repaint", w, h);
        CHECK(fe_paint_loading(p, &next, part, w, dirty, 3), "%dx%d: gauge repaint failed", w, h);
        CHECK(fe_paint_loading(p, &next, mt, w, fe_rect(0, 0, w, h), 2), "%dx%d: repaint failed", w, h);
        for (long i = 0; i < (long)w * h; i++) step_diff += part[i] != mt[i];
        CHECK(step_diff == 0, "%dx%d: repainting the gauges alone differs from a full paint in %ld pixels", w, h, step_diff);
        art = fe_view_rect(&l.view, l.art);
        CHECK(art.left <= 0 || (full[(long)(h / 2) * w + 2] == 0xFF000000u && full[(long)(h / 2) * w + w - 3] == 0xFF000000u),
              "%dx%d: beside the 4:3 picture the screen is black", w, h);
        CHECK(art.top <= 0 || (full[(long)2 * w + w / 2] == 0xFF000000u && full[(long)(h - 3) * w + w / 2] == 0xFF000000u),
              "%dx%d: above and below the 4:3 picture the screen is black", w, h);
        free(full);
        free(part);
        free(mt);
    }
    for (int k = 0; k < SCREEN_COUNT; k++) {
        const int w = k_screens[k].w, h = k_screens[k].h;
        uint32_t* px = surface(w, h, 0x12345678u);
        ld_scene_t s;
        long uncovered = 0;
        memset(&s, 0, sizeof s);
        s.kind = LD_SCENE_MESSAGE;
        s.screen_w = w;
        s.screen_h = h;
        strcpy(s.message, "Loading Level.  Please Wait.");
        CHECK(px && fe_paint_loading(p, &s, px, w, fe_rect(0, 0, w, h), 2), "%dx%d: the message cannot be painted", w, h);
        if (!px) continue;
        CHECK((px[0] >> 24) == 0 && (px[(long)(h - 1) * w + w - 1] >> 24) == 0, "%dx%d: the message leaves the screen clear",
              w, h);
        /* the game's own line: DrawTextEx centred in the System font, about 230x16 screen pixels at any resolution */
        for (int y = h / 2 - 12; y < h / 2 + 12; y++)
            for (int x = w / 2 - 140; x < w / 2 + 140; x++) uncovered += (px[(long)y * w + x] >> 24) != 255;
        CHECK(uncovered == 0, "%dx%d: the plaque leaves %ld pixels of the game's line uncovered", w, h, uncovered);
        free(px);
    }
    {
        uint32_t px[16];
        ld_scene_t s = loader_scene(4, 4, 0.0f, 0.0f), none;
        memset(&none, 0, sizeof none);
        CHECK(!fe_paint_loading(p, &none, px, 4, fe_rect(0, 0, 4, 4), 1), "an empty scene is not painted");
        s.screen_w = 0;
        CHECK(!fe_paint_loading(p, &s, px, 4, fe_rect(0, 0, 4, 4), 1), "a zero-sized screen is not painted");
        s = loader_scene(4, 4, 0.0f, 0.0f);
        s.art565 = NULL;
        s.art_key = 0xBAD;
        CHECK(fe_paint_loading(p, &s, px, 4, fe_rect(0, 0, 0, 0), 1), "nothing to repaint is not an error");
        CHECK(!fe_paint_loading(p, &s, px, 4, fe_rect(0, 0, 4, 4), 1), "a loading screen without a picture is not painted");
    }
    fe_painter_destroy(p);
}

/* A bottom-up 24-bit BMP of a horizontal gradient, which WIC decodes like any HD art file. */
static int write_bmp(const char* path, int w, int h) {
    unsigned char head[54];
    size_t stride = ((size_t)w * 3 + 3) & ~(size_t)3;
    unsigned char* row = (unsigned char*)calloc(1, stride);
    FILE* f = fopen(path, "wb");
    uint32_t size = (uint32_t)(54 + stride * h);
    if (!f || !row) {
        if (f) fclose(f);
        free(row);
        return 0;
    }
    memset(head, 0, sizeof head);
    head[0] = 'B';
    head[1] = 'M';
    memcpy(head + 2, &size, 4);
    head[10] = 54;
    head[14] = 40;
    memcpy(head + 18, &w, 4);
    memcpy(head + 22, &h, 4);
    head[26] = 1;
    head[28] = 24;
    fwrite(head, 1, 54, f);
    for (int x = 0; x < w; x++) {
        row[x * 3 + 0] = (unsigned char)(x * 255 / w);
        row[x * 3 + 1] = 90;
        row[x * 3 + 2] = (unsigned char)(255 - x * 255 / w);
    }
    for (int y = 0; y < h; y++) fwrite(row, 1, stride, f);
    fclose(f);
    free(row);
    return 1;
}

static void test_fullscreen_art(void) {
    static const int k_sizes[][2] = {{ 64, 48 }, { 96, 54 }, { 96, 60 }, { 112, 48 }};
    static const int k_images[][2] = {{ 3, 10 }, { 10, 3 }, { 7, 7 }};
    fe_painter_t* painter = fe_painter_create();
    CHECK(painter != NULL, "the fullscreen loading painter starts");
    if (!painter) return;
    for (int i = 0; i < (int)(sizeof k_images / sizeof k_images[0]); i++) {
        uint32_t art[49];
        for (int j = 0; j < (int)(sizeof art / sizeof art[0]); j++) art[j] = 0xFF426588u;
        for (int k = 0; k < (int)(sizeof k_sizes / sizeof k_sizes[0]); k++) {
            const int w = k_sizes[k][0], h = k_sizes[k][1];
            double crop[4];
            uint32_t* pixels = surface(w, h, 0);
            ld_scene_t s = {0};
            s.kind = LD_SCENE_LOADER;
            s.fullscreen = 1;
            s.screen_w = w;
            s.screen_h = h;
            s.art32 = art;
            s.art_w = k_images[i][0];
            s.art_h = k_images[i][1];
            s.art_key = (uint32_t)(i + 1);
            fe_photo_cover(s.art_w, s.art_h, w, h, crop);
            CHECK(fabs((crop[2] - crop[0]) / (crop[3] - crop[1]) - (double)w / h) < 1e-9 &&
                      fabs(crop[0] + crop[2] - s.art_w) < 1e-9 && fabs(crop[1] + crop[3] - s.art_h) < 1e-9 &&
                      (crop[0] == 0 || crop[1] == 0), "cover preserves the ratio and crops only the excess at %dx%d", w, h);
            CHECK(pixels && fe_paint_loading(painter, &s, pixels, w, fe_rect(0, 0, w, h), 1), "paint the custom art");
            if (pixels) {
                int filled = 0;
                for (int j = 0; j < w * h; j++) filled += pixels[j] == art[0];
                CHECK(filled == w * h, "the image covers all %d pixels at %dx%d", w * h, w, h);
            }
            free(pixels);
        }
        fe_painter_trim(painter);
    }
    fe_painter_destroy(painter);
}

static void test_hd_art(void) {
    char dir[MAX_PATH], good[MAX_PATH], bad[MAX_PATH], missing[MAX_PATH];
    sp_image_t art;
    fe_painter_t* p;
    GetTempPathA(sizeof dir, dir);
    snprintf(good, sizeof good, "%sjpt_loading_art_%lu.bmp", dir, GetCurrentProcessId());
    snprintf(bad, sizeof bad, "%sjpt_loading_art_%lu.png", dir, GetCurrentProcessId());
    snprintf(missing, sizeof missing, "%sjpt_loading_art_none_%lu.png", dir, GetCurrentProcessId());
    CHECK(write_bmp(good, 1440, 1080), "the test picture cannot be written");
    {
        FILE* f = fopen(bad, "wb");
        if (f) {
            fputs("\x89PNG\r\n\x1a\nnot really a picture at all", f);
            fclose(f);
        }
    }
    CHECK(sp_image_load(good, 1000, 500, &art) && art.width == 667 && art.height == 500,
          "an HD picture larger than its place is made smaller, shape kept (%dx%d)", art.width, art.height);
    CHECK(art.pixels && (art.pixels[0] >> 24) == 255 && (art.pixels[0] & 0xFF) < 40 && ((art.pixels[0] >> 16) & 0xFF) > 200,
          "the decoded picture is opaque BGRA");
    p = fe_painter_create();
    if (p && art.pixels) {
        const int w = 3440, h = 1440;
        uint32_t* px = surface(w, h, 0);
        ld_scene_t s = loader_scene(w, h, 0.5f, 0.0f);
        s.art565 = NULL;
        s.art32 = art.pixels;
        s.art_w = art.width;
        s.art_h = art.height;
        s.art_key = 0x4D;
        CHECK(px && fe_paint_loading(p, &s, px, w, fe_rect(0, 0, w, h), 4), "an HD picture is painted");
        free(px);
        fe_painter_trim(p);
    }
    fe_painter_destroy(p);
    save_preview_free(&art);
    CHECK(sp_image_load(good, 4000, 4000, &art) && art.width == 1440 && art.height == 1080, "a picture that fits keeps its size");
    save_preview_free(&art);
    CHECK(!sp_image_load(bad, 2000, 1000, &art) && !art.pixels, "a corrupt picture is refused");
    CHECK(!sp_image_load(missing, 2000, 1000, &art) && !art.pixels, "a missing picture is refused");
    CHECK(!sp_image_load(good, 0, 1000, &art) && !art.pixels, "a picture with no room is refused");
    DeleteFileA(good);
    DeleteFileA(bad);
}

static void dump_screens(const char* dir) {
    static const int sizes[][2] = { { 2560, 1920 }, { 1920, 1080 }, { 2560, 1600 }, { 3440, 1440 }, { 5120, 1440 } };
    fe_painter_t* p = fe_painter_create();
    if (!p) return;
    for (int i = 0; i < LD_TABLE_ROWS; i++) {
        char path[MAX_PATH], slot[LD_SLOT_BYTES];
        int retail = 0;
        ld_slot_name(ld_retail_table[i].image, slot, sizeof slot);
#ifdef JPT_SOURCE_DIR
        snprintf(path, sizeof path, "%s/game/data/%s_0.tga", JPT_SOURCE_DIR, ld_retail_table[i].image);
        for (char* c = path; *c; c++)
            if (*c == '\\') *c = '/';
        retail = load_li_tga(path, &g_art[0][0]);
#else
        (void)path;
#endif
        if (!retail) synthetic_art();
        for (int k = 0; k < 5; k++) {
            int w = sizes[k][0], h = sizes[k][1];
            uint32_t* px;
            ld_scene_t s;
            if (i != 2 && k != 1) continue;
            px = surface(w, h, 0);
            s = loader_scene(w, h, 0.63f, 0.0f);
            s.art565 = &g_art[0][0];
            s.art_key = 0x100u + (uint32_t)i;
            if (px && fe_paint_loading(p, &s, px, w, fe_rect(0, 0, w, h), 8)) write_ppm(dir, slot, w, h, px);
            free(px);
        }
    }
    {
        uint32_t* px = surface(1920, 1080, 0);
        ld_scene_t s;
        memset(&s, 0, sizeof s);
        s.kind = LD_SCENE_MESSAGE;
        s.screen_w = 1920;
        s.screen_h = 1080;
        strcpy(s.message, "Loading Level.  Please Wait.");
        if (px && fe_paint_loading(p, &s, px, 1920, fe_rect(0, 0, 1920, 1080), 8)) write_ppm(dir, "loading_message", 1920, 1080, px);
        free(px);
    }
    fe_painter_destroy(p);
    synthetic_art();
}

/* Presents around a level load, in the game's order; the hold decides what reaches the screen. */
enum { P_GAME, P_VIDEO, P_MESSAGE, P_LOAD_START, P_CLEAR, P_LOADER, P_LOAD_END, P_UI_FRAME };

typedef struct {
    int shown_blank, shown_loader, shown_game, held, shown_video;
} hold_run_t;

static hold_run_t run_hold(const int* steps, int n, uint32_t ms_per_step) {
    load_hold_t h;
    hold_run_t r;
    uint32_t now = 1000;
    memset(&h, 0, sizeof h);
    memset(&r, 0, sizeof r);
    for (int i = 0; i < n; i++, now += ms_per_step) {
        switch (steps[i]) {
        case P_LOAD_START:
        case P_LOAD_END: load_hold_arm(&h, now); break;
        case P_UI_FRAME: load_hold_release(&h); break;
        case P_GAME: r.shown_game++; break;
        case P_VIDEO:
            if (load_hold_present(&h, 0, now)) r.held++;
            else r.shown_video++;
            break;
        case P_MESSAGE:
        case P_LOADER:
            if (load_hold_present(&h, 1, now)) r.held++;
            else r.shown_loader++;
            break;
        case P_CLEAR:
            if (load_hold_present(&h, 0, now)) r.held++;
            else r.shown_blank++;
            break;
        }
    }
    return r;
}

static void test_transitions(void) {
    static const int next_level[] = { P_UI_FRAME, P_GAME, P_MESSAGE, P_LOAD_START, P_CLEAR, P_CLEAR, P_CLEAR, P_LOADER, P_LOADER,
                                      P_LOADER, P_LOAD_END, P_CLEAR, P_CLEAR, P_CLEAR, P_UI_FRAME, P_GAME };
    static const int new_game[] = { P_VIDEO, P_VIDEO, P_LOAD_START, P_LOADER, P_LOADER, P_LOAD_END, P_CLEAR, P_CLEAR, P_CLEAR,
                                    P_UI_FRAME, P_GAME };
    static const int no_loader[] = { P_LOAD_START, P_CLEAR, P_CLEAR, P_CLEAR, P_CLEAR, P_CLEAR, P_CLEAR, P_LOAD_END, P_UI_FRAME, P_GAME };
    static const int credits[] = { P_UI_FRAME, P_VIDEO, P_VIDEO, P_VIDEO, P_UI_FRAME };
    hold_run_t r = run_hold(next_level, (int)(sizeof next_level / sizeof next_level[0]), 50);
    CHECK(r.shown_blank == 0 && r.held == 6 && r.shown_loader == 4 && r.shown_game == 2,
          "next level: no blank frame between the last game frame, the message, the loading screen and the new level "
          "(blank %d, held %d, loading %d)", r.shown_blank, r.held, r.shown_loader);
    r = run_hold(new_game, (int)(sizeof new_game / sizeof new_game[0]), 50);
    CHECK(r.shown_video == 2 && r.shown_blank == 0 && r.held == 3 && r.shown_loader == 2,
          "new game: the intro video is untouched, the loading screen stays until the first frame (video %d, blank %d)",
          r.shown_video, r.shown_blank);
    r = run_hold(no_loader, (int)(sizeof no_loader / sizeof no_loader[0]), 50);
    CHECK(r.held == LOAD_HOLD_MAX_PRESENTS && r.shown_blank == 6 - (int)LOAD_HOLD_MAX_PRESENTS,
          "presents the hold does not know are let through after its cap (held %d, shown %d)", r.held, r.shown_blank);
    r = run_hold(next_level, (int)(sizeof next_level / sizeof next_level[0]), LOAD_HOLD_MAX_MS);
    CHECK(r.shown_blank > 0, "a hold never outlasts its time cap");
    r = run_hold(credits, (int)(sizeof credits / sizeof credits[0]), 50);
    CHECK(r.held == 0 && r.shown_video == 3, "videos outside a level load are never held");
}

void loading_tests(int* checks, int* failures, const char* dump_dir) {
    g_checks = checks;
    g_failures = failures;
    synthetic_art();
    test_inventory();
    load_retail_resources();
    test_retail_resources();
    test_layout();
    test_diff();
    test_transitions();
    test_painter();
    test_composition();
    test_fullscreen_art();
    test_hd_art();
    if (dump_dir) dump_screens(dump_dir);
}
