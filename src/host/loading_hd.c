/*
 * The HD loading screen. The level load (0x004142C0) opens the game's loading window, CLoaderWnd, which draws itself and
 * Blts the screen to the front at each step of progress (0x00415AD0). Around that draw the renderer is handed a layer
 * painted from the window's own state (the level's picture, its bars and their captions), and the game's present shows
 * it. The "Loading Level" line the game writes on the front before a level change (0x00413040) gets a plaque the same
 * way. Whatever the layer cannot show is left to the game's own screen.
 */
#include "guest_abi.h"
#include "frontend_platform.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frontend_assets.h"
#include "frontend_hd.h"
#include "jpt_custom_level.h"
#include "jpt_display.h"
#include "jpt_fs.h"
#include "jpt_geometry_bridge.h"
#include "jpt_l10n.h"
#include "jpt_level_gate.h"
#include "jpt_level_scripts.h"
#include "jpt_picture.h"
#include "jpt_save.h"
#include "jpt_tr.h"
#include "l10n.h"
#include "level_session.h"
#include "loading_hd.h"
#include "save_preview.h"

#define LEVEL_LOAD_VA GVA(0x004142C0)
#define NEW_GAME_SCENE GVA(0x00661290)
#define LOADER_DRAW_VA GVA(0x00415AD0)
#define SCREEN_MESSAGE_VA GVA(0x00413040)
#define LOADING_LEVEL_STRING 37u
#define LOADER_VTABLE GVA(0x006467A0)
#define SCENE_NAME GVA(0x0066E342)
#define ART_TABLE GVA(0x006610D0)
#define ART_ROW 0x28u
#define ART_IMAGE 0x14u
#define GAME_INSTANCE GVA(0x0066E05C)
#define SCREEN_RASTER GVA(0x0073DC40)
#define RASTER_DISPLAY_W 0x7Cu
#define RASTER_DISPLAY_H 0x80u
#define WND_CONTROLS_BEGIN 0x20u
#define WND_CONTROLS_END 0x24u
#define WND_BACKGROUND 0x2Cu
#define CTRL_FLAGS 0x08u
#define CTRL_VISIBLE 4u
#define CTRL_ID 0x0Cu
#define CTRL_RECT 0x10u
#define VT_TEXTBOX GVA(0x006457B8)
#define VT_STATIC GVA(0x006455B0)
#define VT_PROGRESS GVA(0x00645974)
#define TEXT_STRING 0x28u
#define TEXT_FG 0x30u
#define BAR_MIN 0x20u
#define BAR_MAX 0x24u
#define BAR_POS 0x28u
#define BAR_COLOR 0x30u
#define TEXT_SHADOW_COLOR 0x34u
#define TEXT_SHADOW_OFFSET 0x38u
#define TEXT_DT 0x3Cu
#define TEXT_SHADOW 0x40u
#define TEXT_POINTS 0x4Eu
#define TEXT_WEIGHT 0x50u
#define STATIC_TRANSPARENT 0x20u
#define STATIC_IMAGE 0x24u
#define RASTER_W 0x08u
#define RASTER_H 0x0Cu
#define RASTER_BPP 0x10u
#define RASTER_PITCH 0x14u
#define RASTER_BITS 0x18u
#define ART_W 640
#define ART_H 480
#define CAPTION_REACH 40
#define SCENE_CAP 64
#define LOG_LIMIT 24

static struct {
    recomp_func_t level_lifted, draw_lifted, message_lifted;
    load_hold_t hold;
    int loading, drawing, messaging;
    ld_scene_t previous;
    int have_previous;
    uint32_t* layer;
    int layer_w, layer_h;
    sp_image_t art;
    char art_slot[LD_SLOT_BYTES], art_path[JPT_PATH_MAX];
    int art_tried, art_custom, fullscreen_layer;
    unsigned art_session, art_generation;
    char scene[SCENE_CAP], slot[LD_SLOT_BYTES], refusal[96];
    unsigned updates, held;
    int shown, painted_logged, loads_logged, held_logged, omitted;
    uint32_t new_game_name; /* guest memory: on Linux it belongs to one boot's guest heap */
} L;

static int read32(uint32_t va, uint32_t* out) { return guest_read32(va, out); }

static uint32_t peek32(uint32_t va) {
    uint32_t v = 0;
    return read32(va, &v) ? v : 0;
}

static int read_rect(uint32_t va, fe_rect_t* r) {
    uint32_t v[4];
    for (int i = 0; i < 4; i++)
        if (!read32(va + 4u * (uint32_t)i, &v[i]) || (int32_t)v[i] < -32768 || (int32_t)v[i] > 32768) return 0;
    *r = fe_rect((int32_t)v[0], (int32_t)v[1], (int32_t)v[2], (int32_t)v[3]);
    return 1;
}

static uint32_t rgb_of_565(uint32_t c) {
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return ((r * 255 / 31) << 16) | ((g * 255 / 63) << 8) | (b * 255 / 31);
}

static uint32_t rgb_of_colorref(uint32_t c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }

/* The level's picture as CLoaderWnd laid it: 640x480, centred in its screen-sized background raster. */
static int read_art(uint32_t loader, ld_scene_t* s, int* origin_x, int* origin_y) {
    uint32_t raster = peek32(loader + WND_BACKGROUND), w, h, bpp, pitch, bits;
    if (!raster || !read32(raster + RASTER_W, &w) || !read32(raster + RASTER_H, &h) || !read32(raster + RASTER_BPP, &bpp) ||
        !read32(raster + RASTER_PITCH, &pitch) || !read32(raster + RASTER_BITS, &bits))
        return 0;
    if (!bits || w < ART_W || h < ART_H || !jpt_raster_565_valid(w, h, bpp, pitch, 16384) ||
        !guest_readable(bits, (pitch * (h - 1u) + w) * 2u))
        return 0;
    *origin_x = (int)w / 2 - ART_W / 2;
    *origin_y = (int)h / 2 - ART_H / 2;
    s->art565 = (const uint16_t*)ADDR(bits) + (size_t)*origin_y * pitch + *origin_x;
    s->art_w = ART_W;
    s->art_h = ART_H;
    s->art_pitch = (int)pitch;
    s->art_key = fe_hash_pixels(s->art565, ART_W, ART_H, (int)pitch, 7);
    return 1;
}

/* The picture's slot, by the game's own rule over its own table. */
static void read_slot(char* slot, int cap, char* image, size_t image_cap) {
    char scene[SCENE_CAP], names[LD_TABLE_ROWS][24], images[LD_TABLE_ROWS][24];
    const char* scenes[LD_TABLE_ROWS];
    int row;
    slot[0] = 0;
    image[0] = 0;
    if (!guest_read_string(SCENE_NAME, scene, sizeof scene)) scene[0] = 0;
    for (int i = 0; i < LD_TABLE_ROWS; i++) {
        uint32_t at = ART_TABLE + ART_ROW * (uint32_t)i;
        if (!guest_read_string(at, names[i], ART_IMAGE + 1) || !guest_read_string(at + ART_IMAGE, images[i], ART_IMAGE + 1)) return;
        scenes[i] = names[i];
    }
    row = ld_select(scene, scenes, LD_TABLE_ROWS);
    if (row >= 0 && images[row][0]) {
        ld_slot_name(images[row], slot, cap);
        snprintf(image, image_cap, "%s_0.tga", images[row]);
    }
}

typedef struct {
    fe_rect_t rect;
    int32_t id;
    char text[LD_TEXT_BYTES];
    uint32_t color;
    ld_text_t style;
    int used;
} caption_t;

typedef struct {
    fe_rect_t rect;
    int32_t id, lo, hi, pos;
    uint32_t color;
} bar_t;

typedef struct {
    ld_picture_t art;
    int used;
} picture_t;

static int refuse(const char* why) {
    if (strcmp(L.refusal, why)) {
        strncpy(L.refusal, why, sizeof L.refusal - 1);
        if (L.loads_logged < LOG_LIMIT) host_log("loading", "the game's own loading screen is shown: %s", why);
    }
    return 0;
}

enum { OMIT_CONTROL = 1, OMIT_BAR = 2, OMIT_TEXT = 4 };

/* One part of the window the HD screen cannot show: left out, the rest of the screen stays HD. */
static void omit(int kind, const char* what) {
    if (L.omitted & kind) return;
    L.omitted |= kind;
    if (L.loads_logged < LOG_LIMIT) host_log("loading", "warning: left out of the HD loading screen: %s", what);
}

/* As the game draws them: a text box only while visible, a progress bar always (CUIProgressBar's draw, 0x00407BC0,
 * never reads the visible bit, and loader.ddf's bars have it clear). */
static int drawn_by_game(uint32_t vt, uint32_t flags) { return vt == VT_PROGRESS || (flags & CTRL_VISIBLE); }

static void sort_by_top(void* items, int count, size_t size, size_t rect_at) {
    char tmp[sizeof(caption_t) > sizeof(bar_t) ? sizeof(caption_t) : sizeof(bar_t)];
    char* base = (char*)items;
    for (int i = 1; i < count; i++)
        for (int j = i; j > 0; j--) {
            char *a = base + (size_t)(j - 1) * size, *b = base + (size_t)j * size;
            if (((const fe_rect_t*)(b + rect_at))->top >= ((const fe_rect_t*)(a + rect_at))->top) break;
            memcpy(tmp, a, size);
            memcpy(a, b, size);
            memcpy(b, tmp, size);
        }
}

/* loader.ddf names each bar by id: text 1000 is bar 100's caption, text 1001 bar 101's; any other bar takes the
 * nearest unused text just above it. */
#define CAPTION_ID_OFFSET 900

static int caption_of(caption_t* captions, int count, const bar_t* bar) {
    int best = -1;
    for (int i = 0; i < count; i++)
        if (!captions[i].used && captions[i].id == (int64_t)bar->id + CAPTION_ID_OFFSET) return i;
    for (int i = 0; i < count; i++) {
        fe_rect_t r = captions[i].rect;
        if (captions[i].used || r.bottom > bar->rect.top || bar->rect.top - r.bottom > CAPTION_REACH || r.right <= bar->rect.left ||
            r.left >= bar->rect.right)
            continue;
        if (best < 0 || r.bottom > captions[best].rect.bottom) best = i;
    }
    return best;
}

static void read_text_style(uint32_t c, fe_rect_t rect, ld_text_t* t) {
    uint8_t points = 12;
    uint32_t offset = peek32(c + TEXT_SHADOW_OFFSET) & 0xFF;
    if (guest_readable(c + TEXT_POINTS, 1)) points = *(const volatile uint8_t*)ADDR(c + TEXT_POINTS);
    t->rect = rect;
    t->points = points;
    t->weight = (int)(peek32(c + TEXT_WEIGHT) & 0xFFFF);
    t->flags = frontend_hd_text_flags(peek32(c + TEXT_DT));
    t->shadow_offset = (peek32(c + TEXT_SHADOW) & 0xFF) && offset && offset <= 8 ? (uint8_t)offset : 0;
    t->shadow_color = t->shadow_offset ? rgb_of_colorref(peek32(c + TEXT_SHADOW_COLOR)) : 0;
}

static void read_caption(uint32_t c, int32_t id, fe_rect_t r, int translate, caption_t* captions, int* count) {
    caption_t* t = &captions[*count];
    t->rect = r;
    t->id = id;
    t->used = 0;
    t->color = rgb_of_colorref(peek32(c + TEXT_FG));
    read_text_style(c, r, &t->style);
    if (!guest_read_string(peek32(c + TEXT_STRING), t->text, sizeof t->text)) t->text[0] = 0;
    if (t->text[0]) {
        const char* label = translate ? l10n_label(t->text) : NULL;
        if (label) snprintf(t->text, sizeof t->text, "%s", label);
        (*count)++;
    }
}

static void read_bar(uint32_t c, int32_t id, fe_rect_t r, bar_t* bars, int* count) {
    bar_t* b = &bars[(*count)++];
    b->rect = r;
    b->id = id;
    b->lo = (int32_t)peek32(c + BAR_MIN);
    b->hi = (int32_t)peek32(c + BAR_MAX);
    b->pos = (int32_t)peek32(c + BAR_POS);
    b->color = guest_readable(c + BAR_COLOR, 2) ? rgb_of_565(*(const volatile uint16_t*)ADDR(c + BAR_COLOR)) : 0xFF4100;
}

static void read_picture(uint32_t c, fe_rect_t r, ld_picture_t* out) {
    uint8_t keyed = 1;
    if (guest_readable(c + STATIC_TRANSPARENT, 1)) keyed = *(const volatile uint8_t*)ADDR(c + STATIC_TRANSPARENT);
    out->rect = r;
    out->keyed = keyed != 0;
    if (!frontend_hd_read_image(peek32(c + STATIC_IMAGE), &out->bits, &out->w, &out->h, &out->pitch)) out->bits = NULL;
}

/* The static control whose picture holds the bar, as the game draws the bar over it. */
static picture_t* frame_of(picture_t* pictures, int count, const bar_t* bar) {
    for (int i = 0; i < count; i++) {
        const ld_picture_t* p = &pictures[i].art;
        if (p->bits && bar->rect.left >= p->rect.left && bar->rect.top >= p->rect.top && bar->rect.right <= p->rect.left + p->w &&
            bar->rect.bottom <= p->rect.top + p->h)
            return &pictures[i];
    }
    return NULL;
}

static fe_rect_t shifted(fe_rect_t r, int dx, int dy) { return fe_rect(r.left - dx, r.top - dy, r.right - dx, r.bottom - dy); }

static void make_gauge(ld_gauge_t* g, const bar_t* bar, caption_t* caption, const ld_picture_t* frame, int dx, int dy) {
    double span = (double)bar->hi - bar->lo;
    g->fraction = span > 0 ? (float)(((double)bar->pos - bar->lo) / span) : 0.0f;
    if (!(g->fraction > 0.0f)) g->fraction = 0.0f;
    if (g->fraction > 1.0f) g->fraction = 1.0f;
    g->color = bar->color;
    g->bar = shifted(bar->rect, dx, dy);
    g->text_color = caption ? caption->color : 0xFFFFFF;
    g->caption[0] = 0;
    if (frame) {
        g->frame = shifted(frame->rect, dx, dy);
        g->frame_bits = frame->bits;
        g->frame_w = frame->w;
        g->frame_h = frame->h;
        g->frame_pitch = frame->pitch;
        g->frame_keyed = frame->keyed;
        g->frame_key = frame->bits[0];
        g->frame_hash = fe_hash_pixels(frame->bits, frame->w, frame->h, frame->pitch, 1);
    }
    if (!caption) return;
    caption->used = 1;
    g->text = caption->style;
    g->text.rect = shifted(g->text.rect, dx, dy);
    strcpy(g->caption, caption->text);
}

static int read_controls(uint32_t loader, ld_scene_t* s, int dx, int dy) {
    caption_t captions[LD_MAX_CONTROLS];
    bar_t bars[LD_MAX_CONTROLS];
    picture_t pictures[LD_MAX_CONTROLS];
    int caption_count = 0, bar_count = 0, picture_count = 0;
    uint32_t begin = peek32(loader + WND_CONTROLS_BEGIN), end = peek32(loader + WND_CONTROLS_END);
    const int translate = !s->fullscreen || !jpt_custom_level_menu_replaced("loader.ddf");
    if (begin == end && s->fullscreen) return 1;
    if (end < begin || (end - begin) % 4 || (end - begin) / 4 > LD_MAX_CONTROLS || !guest_readable(begin, end - begin)) {
        if (!s->fullscreen) return refuse("its controls cannot be read");
        omit(OMIT_CONTROL, "the unreadable control list");
        return 1;
    }
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t c = peek32(at), vt, flags, id;
        fe_rect_t r;
        if (!c || !read32(c, &vt) || !read32(c + CTRL_FLAGS, &flags) || !read32(c + CTRL_ID, &id) || !read_rect(c + CTRL_RECT, &r)) {
            omit(OMIT_CONTROL, "a control that cannot be read");
            continue;
        }
        if (!drawn_by_game(vt, flags)) continue;
        if (vt == VT_STATIC) {
            picture_t* picture = &pictures[picture_count++];
            picture->used = 0;
            read_picture(c, r, &picture->art);
        } else if (vt == VT_TEXTBOX) read_caption(c, (int32_t)id, r, translate, captions, &caption_count);
        else if (vt == VT_PROGRESS) {
            if (!s->fullscreen || !fe_rect_empty(r)) read_bar(c, (int32_t)id, r, bars, &bar_count);
        } else omit(OMIT_CONTROL, "a control it does not know");
    }
    sort_by_top(bars, bar_count, sizeof bars[0], offsetof(bar_t, rect));
    sort_by_top(captions, caption_count, sizeof captions[0], offsetof(caption_t, rect));
    if (!s->fullscreen && bar_count > LD_MAX_GAUGES) {
        omit(OMIT_BAR, "a progress bar past the fourth");
        bar_count = LD_MAX_GAUGES;
    }
    for (int i = 0; i < bar_count; i++) {
        int k = caption_of(captions, caption_count, &bars[i]);
        picture_t* frame = frame_of(pictures, picture_count, &bars[i]);
        make_gauge(&s->gauges[i], &bars[i], k >= 0 ? &captions[k] : NULL, frame ? &frame->art : NULL, dx, dy);
        if (frame) frame->used = 1;
    }
    s->gauge_count = bar_count;
    for (int i = 0; s->fullscreen && i < picture_count; i++) {
        ld_picture_t* p = &pictures[i].art;
        if (pictures[i].used || !p->bits) continue;
        p->rect = shifted(p->rect, dx, dy);
        p->hash = fe_hash_pixels(p->bits, p->w, p->h, p->pitch, 1);
        s->pictures[s->picture_count++] = *p;
    }
    for (int i = 0; i < caption_count; i++) {
        if (captions[i].used) continue;
        if (!s->fullscreen && s->note_count == LD_MAX_NOTES) {
            omit(OMIT_TEXT, "a line of text past the second free one");
            break;
        }
        strcpy(s->notes[s->note_count], captions[i].text);
        s->note_text[s->note_count] = captions[i].style;
        s->note_text[s->note_count].rect = shifted(captions[i].style.rect, dx, dy);
        s->note_colors[s->note_count++] = captions[i].color;
    }
    return 1;
}

#ifdef _WIN32
#define ART_SUBFOLDER "assets\\frontend\\loading_hd\\"
#else
#define ART_SUBFOLDER "assets/frontend/loading_hd/"
#endif

static void art_folder(char* out, size_t cap) {
    out[0] = 0;
    if (!fe_host_exe_dir(out, cap)) {
        out[0] = 0;
        return;
    }
    strncat(out, ART_SUBFOLDER, cap - strlen(out) - 1);
}

static const char* base_name(const char* path) {
    const char *a = strrchr(path, '\\'), *b = strrchr(path, '/'), *slash = !a || (b && b > a) ? b : a;
    return slash ? slash + 1 : path;
}

/* The slot's HD picture, if one was drawn: <exe>\assets\frontend\loading_hd\<slot>.png or .jpg, decoded once a load at
 * about the size the picture has on this screen. */
static void load_hd_art(int screen_w, int screen_h, const char* slot) {
    static const char* const k_types[] = { ".png", ".jpg" };
    char folder[MAX_PATH];
    ld_layout_t l;
    fe_rect_t box;
    L.art_tried = 1;
    snprintf(L.art_slot, sizeof L.art_slot, "%s", slot);
    art_folder(folder, sizeof folder);
    ld_layout_make(&l, screen_w, screen_h);
    box = fe_view_rect(&l.view, l.art);
    for (int i = 0; folder[0] && i < 2; i++) {
        if (_snprintf(L.art_path, sizeof L.art_path - 1, "%s%s%s", folder, slot, k_types[i]) < 0) continue;
        L.art_path[sizeof L.art_path - 1] = 0;
        if (!fe_host_file_exists(L.art_path)) continue;
        if (sp_image_load(L.art_path, (box.right - box.left) * 2, box.bottom - box.top, &L.art)) return;
        host_log("loading", "warning: HD art %s could not be read: the game's picture is shown", L.art_path);
    }
    L.art_path[0] = 0;
}

static int load_custom_picture(const char* path) {
    jpt_picture_t picture;
    if (jpt_picture_load(path, &picture)) {
        L.art.pixels = (uint32_t*)picture.bgra;
        L.art.width = (int)picture.width;
        L.art.height = (int)picture.height;
        for (size_t i = 0; i < (size_t)picture.width * picture.height; i++) L.art.pixels[i] |= 0xFF000000u;
    } else if (!sp_image_load(path, JPT_PICTURE_SIDE_MAX, JPT_PICTURE_SIDE_MAX, &L.art)) {
        return 0;
    }
    snprintf(L.art_path, sizeof L.art_path, "%s", path);
    return 1;
}

static void load_custom_art(const ld_scene_t* s, const char* slot, const char* image) {
    char file[JPT_PATH_MAX];
    snprintf(L.art_slot, sizeof L.art_slot, "%s", slot);
    L.art_tried = 1;
    if ((jpt_custom_level_loading_source(file, sizeof file) && load_custom_picture(file)) ||
        (jpt_custom_level_loading_background(file, sizeof file) && load_custom_picture(file)) ||
        (jpt_custom_level_loading_slot(image, 0, file, sizeof file) && load_custom_picture(file)))
        return;
    if (slot[0]) load_hd_art(s->screen_w, s->screen_h, slot);
    if (!L.art.pixels && jpt_custom_level_loading_slot(image, 1, file, sizeof file)) load_custom_picture(file);
}

static void use_hd_art(ld_scene_t* s, const char* slot, const char* image) {
    const unsigned session = jpt_custom_level_serial();
    if (L.art_session != session || L.art_custom != s->fullscreen || strcmp(L.art_slot, slot)) {
        int threads;
        fe_painter_t* painter = L.art.pixels ? frontend_hd_painter(&threads) : NULL;
        if (painter) fe_painter_trim(painter);
        save_preview_free(&L.art);
        L.art_tried = 0;
        L.art_path[0] = 0;
        L.art_session = session;
        L.art_custom = s->fullscreen;
        L.art_generation++;
    }
    if (!L.art_tried) {
        if (s->fullscreen) load_custom_art(s, slot, image);
        else if (slot[0]) load_hd_art(s->screen_w, s->screen_h, slot);
    }
    if (!L.art.pixels || strcmp(L.art_slot, slot)) return;
    s->art32 = L.art.pixels;
    s->art565 = NULL;
    s->art_w = L.art.width;
    s->art_h = L.art.height;
    s->art_key = fe_hash(L.art_generation, &L.art.pixels, sizeof L.art.pixels);
}

int loading_hd_read(uint32_t loader, int screen_w, int screen_h, ld_scene_t* s, char* slot, int slot_cap) {
    char image[LD_SLOT_BYTES + 16];
    int origin_x, origin_y;
    memset(s, 0, sizeof *s);
    slot[0] = 0;
    if (peek32(loader) != LOADER_VTABLE) return refuse("the window in front is not the loading window");
    s->fullscreen = jpt_custom_level_active();
    if (s->fullscreen) {
        uint32_t raster = peek32(loader + WND_BACKGROUND);
        uint32_t w = raster ? peek32(raster + RASTER_W) : 0, h = raster ? peek32(raster + RASTER_H) : 0;
        if (!w || !h || w > 16384 || h > 16384) {
            raster = peek32(SCREEN_RASTER);
            w = raster ? peek32(raster + RASTER_DISPLAY_W) : 0;
            h = raster ? peek32(raster + RASTER_DISPLAY_H) : 0;
        }
        origin_x = w && w <= 16384 ? (int)w / 2 - ART_W / 2 : 0;
        origin_y = h && h <= 16384 ? (int)h / 2 - ART_H / 2 : 0;
    } else {
        if (screen_w <= ART_W || screen_h <= ART_H) return refuse("the screen is no larger than the game's 640x480");
        if (!read_art(loader, s, &origin_x, &origin_y)) return refuse("its picture cannot be read");
    }
    if (!read_controls(loader, s, origin_x, origin_y)) return 0;
    read_slot(slot, slot_cap, image, sizeof image);
    s->kind = LD_SCENE_LOADER;
    s->screen_w = screen_w;
    s->screen_h = screen_h;
    if (s->fullscreen) use_hd_art(s, slot, image);
    return 1;
}

static int ensure_layer(int w, int h) {
    if (L.layer && L.layer_w == w && L.layer_h == h) return 1;
    free(L.layer);
    L.layer = (uint32_t*)malloc(sizeof(uint32_t) * (size_t)w * h);
    L.layer_w = L.layer ? w : 0;
    L.layer_h = L.layer ? h : 0;
    L.have_previous = 0;
    return L.layer != NULL;
}

static void log_first_paint(const ld_scene_t* s, double ms) {
    if (L.painted_logged || L.loads_logged >= LOG_LIMIT) return;
    L.painted_logged = 1;
    if (s->kind == LD_SCENE_MESSAGE)
        host_log("loading", "\"%s\" shown on a plaque at %dx%d (painted in %.1f ms)", s->message, s->screen_w, s->screen_h, ms);
    else if (s->fullscreen && !s->art32)
        host_log("loading", "level \"%s\": no usable loading art at %dx%d", L.scene, s->screen_w, s->screen_h);
    else if (s->art32)
        host_log("loading", "level \"%s\": HD loading screen at %dx%d using %s (%dx%d, painted in %.1f ms)", L.scene, s->screen_w,
                 s->screen_h, base_name(L.art_path), s->art_w, s->art_h, ms);
    else
        host_log("loading", "level \"%s\": HD loading screen at %dx%d using %s_0.tga (painted in %.1f ms)", L.scene, s->screen_w,
                 s->screen_h, L.slot[0] ? L.slot : "the game's picture", ms);
}

/* Paints what changed since the last draw and hands the layer to the renderer for the game's next present. */
static int show(const ld_scene_t* now) {
    int threads = 1, diff;
    fe_painter_t* painter = frontend_hd_painter(&threads);
    ld_layout_t l;
    fe_rect_t dirty, clip;
    double t0, painted;
    if (fe_host_layer_failed()) return refuse("the renderer could not show the HD layer");
    if (!painter) return refuse("the HD painter could not start");
    if (!ensure_layer(now->screen_w, now->screen_h)) return refuse("no memory for the HD layer");
    ld_layout_scene(&l, now);
    diff = ld_scene_diff(L.have_previous ? &L.previous : NULL, now, &l, &dirty);
    clip = diff == LD_DIFF_ALL ? fe_rect(0, 0, now->screen_w, now->screen_h) : dirty;
    t0 = fe_host_ms();
    if (!fe_rect_empty(clip) && !fe_paint_loading(painter, now, L.layer, now->screen_w, clip, threads)) {
        L.have_previous = 0;
        return refuse("the HD layer could not be painted");
    }
    painted = fe_host_ms() - t0;
    if (diff == LD_DIFF_ALL) log_first_paint(now, painted);
    L.previous = *now;
    L.have_previous = 1;
    L.refusal[0] = 0;
    fe_host_layer(L.layer, now->screen_w, now->screen_h, fe_rect_empty(clip) ? NULL : &clip);
    return 1;
}

int loading_hd_screen(int* w, int* h) {
    uint32_t raster;
    int guest_w, guest_h;
    if (jpt_custom_level_active())
        return fe_host_display_built() && fe_host_custom_loading_size(w, h) && *w <= 16384 && *h <= 16384;
    if (!fe_host_layer_available() || !fe_host_display_built() || !read32(SCREEN_RASTER, &raster) || !raster) return 0;
    guest_w = (int)peek32(raster + RASTER_DISPLAY_W);
    guest_h = (int)peek32(raster + RASTER_DISPLAY_H);
    if (guest_w <= 0 || guest_h <= 0 || guest_w > 16384 || guest_h > 16384) return 0;
    return fe_host_loading_size(guest_w, guest_h, w, h) && *w > 0 && *h > 0 && *w <= 16384 && *h <= 16384;
}

static void release(void) {
    int threads;
    fe_painter_t* painter = L.layer || L.art.pixels ? frontend_hd_painter(&threads) : NULL;
    fe_host_layer_release();
    if (painter) fe_painter_trim(painter);
    save_preview_free(&L.art);
    free(L.layer);
    L.layer = NULL;
    L.layer_w = L.layer_h = 0;
    L.fullscreen_layer = 0;
    L.have_previous = 0;
    L.art_tried = 0;
    L.painted_logged = 0;
    L.art_slot[0] = L.art_path[0] = 0;
}

static void loader_draw(void) {
    ld_scene_t now;
    char slot[LD_SLOT_BYTES];
    int w, h, hd = 0;
    uint32_t loader = g_ecx;
    if (g_alias_entry) {
        L.draw_lifted();
        return;
    }
    if (loading_hd_screen(&w, &h) && loading_hd_read(loader, w, h, &now, slot, sizeof slot)) {
        if (!L.scene[0] && !guest_read_string(SCENE_NAME, L.scene, sizeof L.scene)) L.scene[0] = 0;
        if (!L.slot[0]) snprintf(L.slot, sizeof L.slot, "%s", slot);
        if (!now.fullscreen) use_hd_art(&now, slot, NULL);
        hd = show(&now);
    }
    if (hd) {
        L.updates++;
        L.shown = 1;
    }
    L.fullscreen_layer = hd && now.fullscreen;
    fe_host_custom_loading_view(L.fullscreen_layer);
    L.drawing = 1;
    L.draw_lifted();
    L.drawing = 0;
    L.fullscreen_layer = 0;
    if (hd) fe_host_layer(NULL, 0, 0, NULL);
}

static void screen_message(void) {
    ld_scene_t now;
    int w, h, hd = 0;
    if (g_alias_entry) {
        L.message_lifted();
        return;
    }
    if (MEM32(g_esp + 4) == LOADING_LEVEL_STRING && fe_host_layer_available() && loading_hd_screen(&w, &h) && w > ART_W && h > ART_H) {
        const char* translated = jpt_l10n_text_or(LOADING_LEVEL_STRING, NULL);
        memset(&now, 0, sizeof now);
        now.kind = LD_SCENE_MESSAGE;
        now.screen_w = w;
        now.screen_h = h;
        if (translated) snprintf(now.message, sizeof now.message, "%s", translated);
        if (translated ||
            guest_load_string(LOADING_LEVEL_STRING, now.message, sizeof now.message)) {
            frontend_hd_release();
            hd = show(&now);
        }
    }
    L.messaging = 1;
    L.message_lifted();
    L.messaging = 0;
    if (hd) fe_host_layer(NULL, 0, 0, NULL);
}

static void log_load(void) {
    char bars[160];
    int n = 0;
    if (L.loads_logged >= LOG_LIMIT) return;
    if (++L.loads_logged == LOG_LIMIT) host_log("loading", "loading log limit reached");
    if (!L.shown) return;
    bars[0] = 0;
    for (int i = 0; i < L.previous.gauge_count && n < (int)sizeof bars - 1; i++)
        n += _snprintf(bars + n, sizeof bars - 1 - n, "%s%s %.0f%%", i ? ", " : "", L.previous.gauges[i].caption,
                       L.previous.gauges[i].fraction * 100.0f);
    bars[sizeof bars - 1] = 0;
    host_log("loading", "level \"%s\" loaded: %u HD loading screen updates (%s); %u blank presents held so far", L.scene,
             L.updates, bars[0] ? bars : "no bars", L.held);
}

/* A saved game names its level apart from its own file. */
static void tell_custom_level(void) {
    char name[2][MAX_PATH];
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t at = MEM32(g_esp + 4 + 4 * i);
        if (!at || !guest_read_string(at, name[i], sizeof name[i])) name[i][0] = 0;
    }
    jpt_custom_level_scene_loading(name[1][0] ? name[1] : name[0]);
}

/* The game's refusal of a file it cannot read, before it changes anything of its own. */
static int refused(void) {
    char asked[MAX_PATH], file[JPT_PATH_MAX], why[256];
    uint32_t at = MEM32(g_esp + 4);
    jpt_gate_t gate;
    if (!at || !guest_read_string(at, asked, sizeof asked)) return 0;
    if (!fe_host_level_file(asked, file, sizeof file)) {
        if (jpt_save_is_name(asked) || jpt_save_is_temporary(asked)) return 0;
        file[0] = 0;
    }
    gate = jpt_gate_load(file, asked, why, sizeof why);
    if (gate == JPT_GATE_OPEN) return 0;
    host_log("loading", "BLOCKED_PRECHECK: %s was not loaded%s%s: %s", asked, jpt_custom_level_active() ? ", custom level " : "", jpt_custom_level_active() ? jpt_custom_level_package() : "", why);
    fe_host_notice(jpt_tr(jpt_gate_message(gate)));
    g_eax = (uint32_t)-1;
    GUEST_RETURN_STDCALL(2);
    return 1;
}

/* New Game is the one load the game names by its own static scene string. In a custom session the package's start scene replaces
 * it. The path is the handler's own local buffer; the name is read through a pointer, so it is kept in guest memory for the run. */
static int new_game_target(void) {
    char path[MAX_PATH], scene[JPT_CUSTOM_LEVEL_SCENE_CAP];
    const uint32_t at = MEM32(g_esp + 4);
    size_t head = 0;
    if (!jpt_custom_level_active() || MEM32(g_esp + 8) != NEW_GAME_SCENE || !jpt_custom_level_new_game_scene(scene, sizeof scene)) return 1;
    if (!at || !guest_read_string(at, path, sizeof path)) path[0] = 0;
    for (size_t i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == '/') head = i + 1;
    if (!L.new_game_name) L.new_game_name = guest_persist(sizeof scene);
    if (!path[0] || !L.new_game_name || head + strlen(scene) >= sizeof path) {
        host_log("custom-level", "New Game: the start scene %s cannot be loaded from %s", scene, path);
        g_eax = (uint32_t)-1;
        GUEST_RETURN_STDCALL(2);
        return 0;
    }
    memcpy((char*)ADDR(at) + head, scene, strlen(scene) + 1);
    memcpy((void*)ADDR(L.new_game_name), scene, strlen(scene) + 1);
    MEM32(g_esp + 8) = L.new_game_name;
    host_log("custom-level", "New Game of %s: loading %s", jpt_custom_level_package(), scene);
    return 1;
}

static int from_main_menu(void) {
    guest_ui_view_t front;
    return guest_ui_probe(&front) && front.kind == GUEST_WND_MAIN_MENU;
}

/* The game's temporary save, written while its display is rebuilt, is a saved game for the scripts too. */
static void begin_scripts(jpt_level_reason_t reason, const char* path, const char* scene) {
    char save[JPT_PATH_MAX];
    const int saved = path[0] && (jpt_save_is_name(path) || jpt_save_is_temporary(path)) && guest_host_path(path, save, sizeof save);
    jpt_level_scripts_begin(reason, scene, saved ? save : NULL);
}

static void begin_level(void) {
    char path[MAX_PATH], scene[MAX_PATH];
    const uint32_t at = MEM32(g_esp + 4), named = MEM32(g_esp + 8);
    const char* name;
    jpt_level_reason_t reason;
    if (!at || !guest_read_string(at, path, sizeof path)) path[0] = 0;
    if (!named || !guest_read_string(named, scene, sizeof scene)) scene[0] = 0;
    name = scene[0] ? scene : path;
    reason = jpt_session_reason(path[0] && jpt_save_is_name(path), from_main_menu());
    jpt_geometry_invalidate();
    jpt_session_level_begin(reason, name, level_session_source(name));
    begin_scripts(reason, path, name);
}

static void level_load(void) {
    uint32_t result;
    if (g_alias_entry) {
        L.level_lifted();
        return;
    }
    if (!new_game_target() || refused()) return;
    if (jpt_custom_level_active()) tell_custom_level();
    begin_level();
    if (fe_host_layer_available() || jpt_custom_level_active()) {
        frontend_hd_release();
        load_hold_arm(&L.hold, fe_host_tick());
    }
    L.loading = 1;
    L.updates = 0;
    L.shown = 0;
    L.omitted = 0;
    L.scene[0] = L.slot[0] = L.refusal[0] = 0;
    fe_host_level_load_begin();
    L.level_lifted();
    result = g_eax;
    fe_host_level_loaded();
    L.loading = 0;
    fe_host_level_load_done();
    log_load();
    release();
    if (jpt_custom_level_active() && (int32_t)result < 0) {
        fe_host_custom_loading_view(0);
        load_hold_release(&L.hold);
    } else if (fe_host_layer_available() || L.shown) load_hold_arm(&L.hold, fe_host_tick());
    else load_hold_release(&L.hold);
    jpt_session_level_end((int32_t)result >= 0, (int)(int32_t)result);
    jpt_level_scripts_ready((int32_t)result >= 0);
    g_eax = result;
}

int loading_hd_level_loading(void) { return L.loading; }

const uint32_t* loading_hd_fullscreen_layer(int* w, int* h) {
    if (!L.fullscreen_layer) return NULL;
    *w = L.layer_w;
    *h = L.layer_h;
    return L.layer;
}

int loading_hd_present_held(void) {
    int held = load_hold_present(&L.hold, L.drawing || L.messaging, fe_host_tick());
    if (held) {
        L.held++;
        if (!L.held_logged++) host_log("loading", "a blank present around a level load was held: the loading picture stays up");
    }
    if (!held && !L.drawing && !L.loading) fe_host_custom_loading_view(0);
    return held;
}

void loading_hd_ui_frame(void) {
    load_hold_release(&L.hold);
    if (!L.loading && !L.drawing) {
        fe_host_custom_loading_view(0);
        if (L.layer || L.art_tried) release();
    }
}

void loading_hd_install(void) {
    const struct {
        uint32_t va;
        recomp_func_t replacement;
        recomp_func_t* lifted;
    } k[] = {
        { SCREEN_MESSAGE_VA, screen_message, &L.message_lifted },
        { LEVEL_LOAD_VA, level_load, &L.level_lifted },
        { LOADER_DRAW_VA, loader_draw, &L.draw_lifted },
    };
    L.new_game_name = 0;
    fe_host_custom_loading_view(0);
    if (L.layer || L.art_tried) release();
    load_hold_release(&L.hold);
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) guest_override_install(k[i].va, k[i].replacement, k[i].lifted);
}
