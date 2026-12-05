/* What tutorial_prompts.c needs from the host's GDI. Inline on Windows x86; the 64-bit host's are in
 * src/linux/linux_prompts.c. Text arguments are guest addresses. */
#ifndef JPT_TUTORIAL_PROMPTS_PLATFORM_H
#define JPT_TUTORIAL_PROMPTS_PLATFORM_H

#include <stdint.h>

#include "pad_glyphs.h"
#include "tutorial_prompts.h"

#define TP_KEY_PIXEL 0x00FF00FFu /* magenta: the same value as a DIB pixel and as a COLORREF */

#ifndef JPT_NATIVE32
typedef uint32_t tp_font_t;
typedef struct {
    uint32_t* pixels; /* XRGB, top row first */
    int width, height;
} tp_surface_t;

/* An aliased copy of the game's font at a cell height; bold Arial when the game's font is gone. */
tp_font_t tp_font_make(uint32_t game_hfont, int height);
void tp_font_delete(tp_font_t font);
int tp_text_width(tp_font_t font, uint32_t text, int count);
tp_font_t tp_select_font(tp_dc_t dc, tp_font_t font);
uint32_t tp_text_color(tp_dc_t dc);
void tp_set_text_color(tp_dc_t dc, uint32_t colorref);
void tp_text_out(tp_dc_t dc, int x, int y, uint32_t text, int count);
/* The logical box a following draw can change. */
void tp_text_box(tp_dc_t dc, int x0, int y0, int x1, int y1);
uint32_t* tp_surface_create(tp_surface_t* s, int width, int height);
void tp_surface_label(tp_surface_t* s, const pad_glyph_t* g, int height);
/* Copies every pixel that is not TP_KEY_PIXEL. */
void tp_surface_draw(tp_dc_t dc, int x, int y, const tp_surface_t* s, int width, int height);
void tp_surface_release(tp_surface_t* s);
#else
#include <string.h>

#include "host.h"

typedef HFONT tp_font_t;
typedef struct {
    HDC dc;
    HBITMAP bmp;
    HGDIOBJ old;
} tp_surface_t;

static inline tp_font_t tp_font_make(uint32_t game_hfont, int height) {
    HFONT base = (HFONT)(uintptr_t)game_hfont;
    LOGFONTA lf;
    if (!base || GetObjectA(base, sizeof lf, &lf) != sizeof lf) {
        memset(&lf, 0, sizeof lf);
        lf.lfWeight = FW_BOLD;
        lf.lfCharSet = ANSI_CHARSET;
        strcpy(lf.lfFaceName, "Arial");
    }
    lf.lfHeight = height;
    lf.lfWidth = 0;
    lf.lfEscapement = lf.lfOrientation = 0;
    lf.lfQuality = NONANTIALIASED_QUALITY;
    return CreateFontIndirectA(&lf);
}
static inline void tp_font_delete(tp_font_t font) { DeleteObject(font); }
static inline int tp_text_width(tp_font_t font, uint32_t text, int count) {
    static HDC measure;
    HGDIOBJ old;
    SIZE size = { 0, 0 };
    if (!measure) measure = CreateCompatibleDC(NULL);
    if (!measure) return -1;
    old = SelectObject(measure, font);
    if (!GetTextExtentPoint32A(measure, (const char*)ADDR(text), count, &size)) size.cx = 0;
    SelectObject(measure, old);
    return (int)size.cx;
}
static inline tp_font_t tp_select_font(tp_dc_t dc, tp_font_t font) { return (HFONT)SelectObject(dc, font); }
static inline uint32_t tp_text_color(tp_dc_t dc) { return (uint32_t)GetTextColor(dc); }
static inline void tp_set_text_color(tp_dc_t dc, uint32_t colorref) { SetTextColor(dc, (COLORREF)colorref); }
static inline void tp_text_out(tp_dc_t dc, int x, int y, uint32_t text, int count) {
    TextOutA(dc, x, y, (const char*)ADDR(text), count);
}
static inline void tp_text_box(tp_dc_t dc, int x0, int y0, int x1, int y1) {
    POINT corner[2];
    RECT box;
    corner[0].x = x0;
    corner[0].y = y0;
    corner[1].x = x1;
    corner[1].y = y1;
    if (!LPtoDP(dc, corner, 2)) {
        d3dr_text_box(dc, NULL);
        return;
    }
    box.left = min(corner[0].x, corner[1].x);
    box.right = max(corner[0].x, corner[1].x);
    box.top = min(corner[0].y, corner[1].y);
    box.bottom = max(corner[0].y, corner[1].y);
    d3dr_text_box(dc, &box);
}
static inline void tp_surface_release(tp_surface_t* s) {
    if (s->dc) {
        SelectObject(s->dc, s->old);
        DeleteDC(s->dc);
    }
    if (s->bmp) DeleteObject(s->bmp);
    memset(s, 0, sizeof *s);
}
static inline uint32_t* tp_surface_create(tp_surface_t* s, int width, int height) {
    BITMAPINFO bi;
    uint32_t* pixels = NULL;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    s->bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void**)&pixels, NULL, 0);
    s->dc = s->bmp ? CreateCompatibleDC(NULL) : NULL;
    if (!s->dc || !pixels) {
        if (s->bmp) DeleteObject(s->bmp);
        if (s->dc) DeleteDC(s->dc);
        memset(s, 0, sizeof *s);
        return NULL;
    }
    s->old = SelectObject(s->dc, s->bmp);
    return pixels;
}
static inline void tp_surface_label(tp_surface_t* s, const pad_glyph_t* g, int h) {
    HFONT font, old;
    RECT r;
    int cx = (int)(g->text_x * (float)h), cy = (int)(g->text_y * (float)h);
    GdiFlush();
    if (!g->text[0] || g->text_size <= 0.0f) return;
    font = CreateFontA(-(int)(g->text_size * (float)h + 0.5f), 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH, "Arial");
    if (!font) return;
    old = (HFONT)SelectObject(s->dc, font);
    SetBkMode(s->dc, TRANSPARENT);
    SetTextColor(s->dc, RGB((g->text_color >> 16) & 0xFF, (g->text_color >> 8) & 0xFF, g->text_color & 0xFF));
    r.left = cx - h * 4;
    r.right = cx + h * 4;
    r.top = cy - h;
    r.bottom = cy + h;
    DrawTextA(s->dc, g->text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
    SelectObject(s->dc, old);
    DeleteObject(font);
    GdiFlush();
}
static inline void tp_surface_draw(tp_dc_t dc, int x, int y, const tp_surface_t* s, int width, int height) {
    TransparentBlt(dc, x, y, width, height, s->dc, 0, 0, width, height, TP_KEY_PIXEL);
}
#endif

#endif
