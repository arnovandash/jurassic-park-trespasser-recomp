#include "linux_prompts.h"

#include <stdlib.h>
#include <string.h>

#include "linux_gdi32.h"
#include "linux_text.h"
#include "tutorial_prompts_platform.h"

#define LABEL_COVERAGE 128

static unsigned s_glyphs;

tp_font_t tp_font_make(uint32_t game_hfont, int height) { return lx_gdi_font_resized(game_hfont, height); }

void tp_font_delete(tp_font_t font) { lx_gdi_delete_object(font); }

int tp_text_width(tp_font_t font, uint32_t text, int count) { return lx_gdi_text_width(font, (const char*)ADDR(text), count); }

tp_font_t tp_select_font(tp_dc_t dc, tp_font_t font) { return lx_gdi_select_font(dc, font); }

uint32_t tp_text_color(tp_dc_t dc) { return lx_gdi_text_color(dc); }

void tp_set_text_color(tp_dc_t dc, uint32_t colorref) { lx_gdi_set_text_color(dc, colorref); }

void tp_text_out(tp_dc_t dc, int x, int y, uint32_t text, int count) { lx_gdi_text_out(dc, x, y, (const char*)ADDR(text), count); }

void tp_text_box(tp_dc_t dc, int x0, int y0, int x1, int y1) { lx_gdi_text_box(dc, x0, y0, x1, y1); }

uint32_t* tp_surface_create(tp_surface_t* s, int width, int height) {
    s->pixels = width > 0 && height > 0 ? (uint32_t*)calloc((size_t)width * (size_t)height, 4) : NULL;
    s->width = width;
    s->height = height;
    return s->pixels;
}

typedef struct {
    const tp_surface_t* s;
    uint32_t color;
} label_t;

static void label_pixel(void* context, int x, int y, int coverage) {
    const label_t* label = (const label_t*)context;
    if (coverage >= LABEL_COVERAGE && x >= 0 && y >= 0 && x < label->s->width && y < label->s->height)
        label->s->pixels[(size_t)y * (size_t)label->s->width + (size_t)x] = label->color;
}

/* DrawTextA's DT_CENTER | DT_VCENTER | DT_SINGLELINE around the glyph's text centre. */
void tp_surface_label(tp_surface_t* s, const pad_glyph_t* g, int h) {
    label_t label = { s, g->text_color };
    const int cx = (int)(g->text_x * (float)h), cy = (int)(g->text_y * (float)h), n = (int)strlen(g->text);
    lx_text_metrics_t m;
    float scale;
    int x, y;
    if (!n || g->text_size <= 0.0f) return;
    scale = lx_text_scale(-(int)(g->text_size * (float)h + 0.5f));
    lx_text_metrics(scale, &m);
    x = cx - lx_text_width(scale, g->text, n, 1) / 2;
    y = cy - m.height / 2 + m.ascent;
    for (int i = 0; i < n; i++) {
        lx_text_glyph(scale, (uint8_t)g->text[i], 1, x, y, label_pixel, &label);
        x += lx_text_advance(scale, (uint8_t)g->text[i], 1);
    }
}

void tp_surface_draw(tp_dc_t dc, int x, int y, const tp_surface_t* s, int width, int height) {
    if (width == s->width && height == s->height) s_glyphs += (unsigned)lx_gdi_blit_keyed(dc, x, y, s->pixels, width, height, TP_KEY_PIXEL);
}

void tp_surface_release(tp_surface_t* s) {
    free(s->pixels);
    memset(s, 0, sizeof *s);
}

unsigned lx_prompts_glyphs_drawn(void) { return s_glyphs; }

void lx_prompts_install(void) { lx_gdi_set_text_hook(tutorial_prompts_textout); }

void lx_prompts_reset(void) {
    lx_gdi_set_text_hook(NULL);
    tutorial_prompts_reset();
}
