/* The Linux gdi32 layer, called the way the guest calls it. Device contexts, bitmaps, brushes, pens, fonts and regions are tokens
 * (slot and generation, so a stale one fails); DIB sections live in guest memory; a window's device context draws into that
 * window's client surface, and the picture reaches the host window as an unconverted RGB565 frame (virtual backend). */
#include <stdlib.h>

#include "linux_gdi32.h"
#include "linux_text.h"
#include "linux_user32.h"
#include "linux_win32_harness.h"
#include "text_layer.h"

#define SRCCOPY 0x00CC0020u
#define W 640
#define H 480

static uint32_t s_hwnd;

static void make_window(void) {
    uint32_t wc[10] = { 8, FAKE_WNDPROC, 0, 0, 0x00400000u, 0, 0, 0, 0, 0 };
    wc[9] = put_string(g_scratch, "GdiTest");
    gp_copy_out(g_scratch + 0x40, wc, sizeof wc);
    U32(RegisterClassA, 1, g_scratch + 0x40);
    s_hwnd = U32(CreateWindowExA, 12, 0u, g_scratch, put_string(g_scratch + 0x100, "gdi"), 0x90080000u, 0u, 0u, (uint32_t)W, (uint32_t)H, 0u, 0u,
                 0x00400000u, 0u);
}

/* BITMAPINFO at where; returns the DIB section token and the guest address of its bits in *bits. */
static uint32_t make_dib(uint32_t where, int width, int height, int bpp, int bitfields, uint32_t* bits) {
    uint32_t bih[10] = { 40, (uint32_t)width, (uint32_t)height, 1u | ((uint32_t)bpp << 16), bitfields ? 3u : 0u, 0, 0, 0, 0, 0 };
    uint32_t masks[3] = { 0xF800, 0x07E0, 0x001F }, out = where + 0x100, bmp;
    gp_copy_out(where, bih, sizeof bih);
    if (bitfields) gp_copy_out(where + 40, masks, sizeof masks);
    bmp = G32(CreateDIBSection, 6, 0u, where, 0u, out, 0u, 0u);
    *bits = rd(out);
    return bmp;
}

static uint16_t pattern(int x, int y) { return (uint16_t)((x * 31 + y * 17) & 0xFFFF); }

static void test_window_dc(void) {
    uint32_t hdc = U32(GetDC, 1, s_hwnd), hdc2;
    CHECK(hdc != 0 && hdc < 0x01000000u, "GetDC returns a token, not a host pointer (0x%08X)", hdc);
    CHECK(U32(GetDC, 1, s_hwnd + 0x100) == 0, "GetDC of a stale window token fails");
    CHECK(G32(GetDeviceCaps, 2, hdc, 12u) == 16 && G32(GetDeviceCaps, 2, hdc, 8u) == W && G32(GetDeviceCaps, 2, hdc, 10u) == H &&
              G32(GetDeviceCaps, 2, hdc, 14u) == 1 && G32(GetDeviceCaps, 2, hdc, 88u) == 96,
          "the display is 16 bpp, 640x480, one plane, 96 dpi");
    CHECK(U32(ReleaseDC, 2, s_hwnd, hdc) == 1, "ReleaseDC");
    CHECK(U32(ReleaseDC, 2, s_hwnd, hdc) == 0, "a released device context is stale");
    hdc2 = U32(GetDC, 1, s_hwnd);
    CHECK(hdc2 != hdc, "the slot is reused with a new generation (0x%X after 0x%X)", hdc2, hdc);
    U32(ReleaseDC, 2, s_hwnd, hdc2);
}

static void test_objects(void) {
    uint32_t hdc = G32(CreateCompatibleDC, 1, 0u), brush, stock = G32(GetStockObject, 1, 4u), old;
    CHECK(hdc != 0 && G32(GetStockObject, 1, 4u) == stock && stock != 0, "GetStockObject returns the same token every time");
    CHECK(G32(DeleteObject, 1, stock) == 1 && G32(GetStockObject, 1, 4u) == stock, "a stock object is not really deleted");
    brush = G32(CreateSolidBrush, 1, 0x0000FFu);
    CHECK(brush != 0 && brush != stock, "CreateSolidBrush");
    old = G32(SelectObject, 2, hdc, brush);
    CHECK(old == G32(GetStockObject, 1, 0u), "SelectObject returns the previous brush (the white stock brush)");
    CHECK(G32(SelectObject, 2, hdc, old) == brush, "and the brush selected before");
    CHECK(G32(DeleteObject, 1, brush) == 1 && G32(DeleteObject, 1, brush) == 0, "DeleteObject frees it once");
    CHECK(G32(SelectObject, 2, hdc, brush) == 0, "a deleted object is stale");
    CHECK(G32(SetBkMode, 2, hdc, 1u) == 2 && G32(SetBkMode, 2, hdc, 2u) == 1, "SetBkMode returns the previous mode (OPAQUE by default)");
    CHECK(G32(SetTextColor, 2, hdc, 0x123456u) == 0 && G32(GetTextColor, 1, hdc) == 0x123456u, "SetTextColor / GetTextColor");
    CHECK(G32(SetBkColor, 2, hdc, 0x654321u) == 0xFFFFFFu, "SetBkColor returns white by default");
    CHECK(G32(SetMapMode, 2, hdc, 1u) == 1 && G32(SetStretchBltMode, 2, hdc, 3u) == 1 && G32(SetTextAlign, 2, hdc, 6u) == 0, "map, stretch and text-align state");
    {
        uint32_t font = G32(CreateFontA, 14, 0xFFFFFFF4u, 0u, 0u, 0u, 400u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u), tm = g_scratch + 0x2000;
        CHECK(font != 0 && G32(SelectObject, 2, hdc, font) == G32(GetStockObject, 1, 13u), "a font selects over the system font");
        CHECK(G32(GetTextMetricsA, 2, hdc, tm) == 1 && rd(tm) >= 12 && rd(tm) <= 16 && rd(tm + 4) > 0 && rd(tm + 4) + rd(tm + 8) == rd(tm), "GetTextMetricsA reports a cell of about the em height (%u)", rd(tm));
        CHECK(G32(GetTextExtentPointA, 4, hdc, put_string(g_scratch + 0x2100, "abcd"), 4u, g_scratch + 0x2200) == 1 && rd(g_scratch + 0x2200) > 0, "GetTextExtentPointA");
    }
    CHECK(G32(DeleteDC, 1, hdc) == 1 && G32(DeleteDC, 1, hdc) == 0, "DeleteDC frees a memory context once");
}

static uint32_t expected_frame(int bottom_up) {
    static uint8_t buf[W * H * 2];
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint16_t v = pattern(x, bottom_up ? H - 1 - y : y);
            buf[(y * W + x) * 2] = (uint8_t)v, buf[(y * W + x) * 2 + 1] = (uint8_t)(v >> 8);
        }
    return fnv(buf, sizeof buf);
}

static void fill_pattern(uint32_t bits, int rows_reversed) {
    uint16_t* p = (uint16_t*)gm_ptr_checked(bits, W * H * 2, 1);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) p[y * W + x] = pattern(x, rows_reversed ? H - 1 - y : y);
}

static void test_dib_and_blit(void) {
    uint32_t bits = 0, bmp, mem, win, before;
    const lx_virtual_state_t* v = lx_virtual_state();
    bmp = make_dib(g_scratch + 0x4000, W, -H, 16, 1, &bits);
    CHECK(bmp != 0 && bits != 0 && gm_heap_ok(bits), "CreateDIBSection returns a token and guest memory for the bits (0x%08X)", bits);
    mem = G32(CreateCompatibleDC, 1, 0u);
    G32(SelectObject, 2, mem, bmp);
    fill_pattern(bits, 0);
    win = U32(GetDC, 1, s_hwnd);
    before = v->presents;
    CHECK(G32(BitBlt, 9, win, 0u, 0u, (uint32_t)W, (uint32_t)H, mem, 0u, 0u, SRCCOPY) == 1, "BitBlt from the DIB section to the window context");
    CHECK(v->presents == before + 1 && v->last.format == LX_PF_RGB565 && v->last.width == W && v->last.height == H,
          "the blit presented one RGB565 %dx%d frame", v->last.width, v->last.height);
    CHECK(v->last_checksum == expected_frame(0), "the presented pixels are the DIB's pixels, unconverted (0x%08X)", v->last_checksum);

    {
        uint32_t bits_up = 0, bmp_up = make_dib(g_scratch + 0x8000, W, H, 16, 1, &bits_up), mem_up = G32(CreateCompatibleDC, 1, 0u);
        G32(SelectObject, 2, mem_up, bmp_up);
        fill_pattern(bits_up, 1);
        before = v->presents;
        G32(BitBlt, 9, win, 0u, 0u, (uint32_t)W, (uint32_t)H, mem_up, 0u, 0u, SRCCOPY);
        CHECK(v->presents == before + 1 && v->last_checksum == expected_frame(0), "a bottom-up DIB shows with its rows the right way up");
        G32(DeleteDC, 1, mem_up);
        G32(DeleteObject, 1, bmp_up);
    }
    {
        uint32_t bits24 = 0, bmp24 = make_dib(g_scratch + 0xC000, W, -H, 24, 0, &bits24), mem24 = G32(CreateCompatibleDC, 1, 0u);
        static uint8_t red[W * H * 2];
        uint8_t* p = (uint8_t*)gm_ptr_checked(bits24, W * 3 * H, 1);
        G32(SelectObject, 2, mem24, bmp24);
        for (int i = 0; i < W * H; i++) p[i * 3] = 0, p[i * 3 + 1] = 0, p[i * 3 + 2] = 255;
        for (int i = 0; i < W * H; i++) red[i * 2] = 0x00, red[i * 2 + 1] = 0xF8;
        before = v->presents;
        G32(BitBlt, 9, win, 0u, 0u, (uint32_t)W, (uint32_t)H, mem24, 0u, 0u, SRCCOPY);
        CHECK(v->presents == before + 1 && v->last_checksum == fnv(red, sizeof red), "a 24 bpp DIB converts to RGB565 (red = 0xF800)");
        G32(DeleteDC, 1, mem24);
        G32(DeleteObject, 1, bmp24);
    }
    {
        uint32_t small_bits = 0, small = make_dib(g_scratch + 0x10000, 2, -2, 16, 1, &small_bits), small_dc = G32(CreateCompatibleDC, 1, 0u);
        static uint8_t expect[W * H * 2];
        uint16_t quad[4] = { 0xF800, 0x07E0, 0x001F, 0xFFFF };
        gp_copy_out(small_bits, quad, sizeof quad);
        G32(SelectObject, 2, small_dc, small);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint16_t v16 = quad[(y * 2 / H) * 2 + (x * 2 / W)];
                expect[(y * W + x) * 2] = (uint8_t)v16, expect[(y * W + x) * 2 + 1] = (uint8_t)(v16 >> 8);
            }
        before = v->presents;
        CHECK(G32(StretchBlt, 11, win, 0u, 0u, (uint32_t)W, (uint32_t)H, small_dc, 0u, 0u, 2u, 2u, SRCCOPY) == 1, "StretchBlt");
        CHECK(v->presents == before + 1 && v->last_checksum == fnv(expect, sizeof expect), "a 2x2 DIB stretches to four quadrants");
        G32(DeleteDC, 1, small_dc);
        G32(DeleteObject, 1, small);
    }
    G32(DeleteDC, 1, mem);
    CHECK(G32(BitBlt, 9, win, 0u, 0u, 8u, 8u, mem, 0u, 0u, SRCCOPY) == 0, "a deleted source context is stale");
    CHECK(G32(DeleteObject, 1, bmp) == 1, "the DIB section deletes");
    U32(ReleaseDC, 2, s_hwnd, win);
}

static void test_paint(void) {
    static uint8_t red[W * H * 2];
    uint32_t ps = g_scratch + 0x14000, rect = g_scratch + 0x14100, hdc, brush = G32(CreateSolidBrush, 1, 0x0000FFu);
    const lx_virtual_state_t* v = lx_virtual_state();
    unsigned before = v->presents;
    for (int i = 0; i < W * H; i++) red[i * 2] = 0x00, red[i * 2 + 1] = 0xF8;
    U32(SetRect, 5, rect, 0u, 0u, (uint32_t)W, (uint32_t)H);
    hdc = U32(BeginPaint, 2, s_hwnd, ps);
    CHECK(hdc != 0 && rd(ps) == hdc, "BeginPaint returns the context and stores it in PAINTSTRUCT");
    CHECK(U32(FillRect, 3, hdc, rect, brush) == 1, "FillRect with a solid brush");
    CHECK(U32(EndPaint, 2, s_hwnd, ps) == 1, "EndPaint");
    CHECK(v->presents == before + 1 && v->last_checksum == fnv(red, sizeof red), "EndPaint presents the painted client (red fill)");
    G32(DeleteObject, 1, brush);
}

enum { CW = 200, CH = 80, DT_C = 1, DT_R = 2, DT_VC = 4, DT_WB = 0x10, DT_SL = 0x20, DT_NOCLIP_ = 0x100, DT_CALC = 0x400, WHITE16 = 0xFFFF, RED16 = 0xF800, GREY16 = 0x8410, GREEN16 = 0x07E0 };

typedef struct {
    uint32_t dc, bmp, bits;
} canvas_t;

static void clear_canvas(uint32_t bits) {
    uint16_t* p = (uint16_t*)gm_ptr_checked(bits, CW * CH * 2, 1);
    for (int i = 0; i < CW * CH; i++) p[i] = WHITE16;
}

static canvas_t make_canvas(uint32_t where) {
    canvas_t c;
    c.bmp = make_dib(where, CW, -CH, 16, 1, &c.bits);
    c.dc = G32(CreateCompatibleDC, 1, 0u);
    G32(SelectObject, 2, c.dc, c.bmp);
    clear_canvas(c.bits);
    return c;
}

static void free_canvas(canvas_t c) {
    G32(DeleteDC, 1, c.dc);
    G32(DeleteObject, 1, c.bmp);
}

static uint16_t px(canvas_t c, int x, int y) { return ((const uint16_t*)gm_ptr_checked(c.bits, CW * CH * 2, 0))[y * CW + x]; }

typedef struct {
    int x0, y0, x1, y1, ink;
} ink_t;

static ink_t ink_in(canvas_t c, int l, int t, int r, int b) {
    ink_t k = { CW, CH, -1, -1, 0 };
    for (int y = t; y < b; y++)
        for (int x = l; x < r; x++)
            if (px(c, x, y) != WHITE16) {
                if (x < k.x0) k.x0 = x;
                if (y < k.y0) k.y0 = y;
                if (x > k.x1) k.x1 = x;
                if (y > k.y1) k.y1 = y;
                k.ink++;
            }
    return k;
}

static uint32_t region_hash(canvas_t c) {
    static uint8_t buf[CW * CH * 2];
    size_t n = 0;
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < CW; x++) buf[n++] = (uint8_t)px(c, x, y), buf[n++] = (uint8_t)(px(c, x, y) >> 8);
    return fnv(buf, n);
}

static uint32_t set_rect(uint32_t where, int l, int t, int r, int b) {
    U32(SetRect, 5, where, (uint32_t)l, (uint32_t)t, (uint32_t)r, (uint32_t)b);
    return where;
}

static uint32_t draw_text(canvas_t c, const char* text, int l, int t, int r, int b, uint32_t flags) {
    uint32_t rc = set_rect(g_scratch + 0x1F000, l, t, r, b);
    return U32(DrawTextExA, 6, c.dc, put_string(g_scratch + 0x1F100, text), 0xFFFFFFFFu, rc, flags, 0u);
}

static void test_text(void) {
    lx_text_metrics_t m;
    uint32_t font = G32(CreateFontA, 14, 0xFFFFFFF0u, 0u, 0u, 0u, 400u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, put_string(g_scratch + 0x1E000, "Arial"));
    canvas_t c = make_canvas(g_scratch + 0x18000);
    uint32_t rc = g_scratch + 0x1F000, ext = g_scratch + 0x1E100;
    int line_h, text_w, lines;
    ink_t k;
    lx_text_metrics(lx_text_scale(-16), &m);
    G32(SelectObject, 2, c.dc, font);
    G32(SetBkMode, 2, c.dc, 1u);
    G32(SetTextColor, 2, c.dc, 0x0000FFu);
    line_h = m.height;
    G32(GetTextExtentPointA, 4, c.dc, put_string(g_scratch + 0x1E200, "Hello World"), 11u, ext);
    text_w = (int)rd(ext);
    CHECK(text_w > 40 && text_w < 150 && (int)rd(ext + 4) == line_h, "GetTextExtentPointA measures with the rasteriser's advances (%d x %d)", text_w, (int)rd(ext + 4));

    CHECK(G32(TextOutA, 5, c.dc, 10u, 10u, put_string(g_scratch + 0x1E200, "Hello World"), 11u) == 1, "TextOutA");
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink > 100 && k.x0 >= 10 && k.x1 < 10 + text_w + 2 && k.y0 >= 10 && k.y1 < 10 + line_h + 2,
          "TextOutA draws ink inside the string's cell (%d pixels, x %d..%d, y %d..%d)", k.ink, k.x0, k.x1, k.y0, k.y1);
    {
        int exact = 0, off_ramp = 0;
        for (int y = 0; y < CH; y++)
            for (int x = 0; x < CW; x++) {
                uint16_t v = px(c, x, y);
                exact += v == RED16;
                off_ramp += (v >> 11) != 31;
            }
        CHECK(exact > 10, "the text colour reaches the surface as RGB565 red where coverage is full (%d pixels)", exact);
        CHECK(off_ramp == 0, "every pixel keeps full red: a blend of white and red (%d are not)", off_ramp);
    }
    CHECK(px(c, 2, 2) == WHITE16 && px(c, CW - 1, CH - 1) == WHITE16, "transparent mode leaves the background alone");

    clear_canvas(c.bits);
    CHECK(draw_text(c, "Hello World", 10, 10, 190, 70, 0) == (uint32_t)line_h, "DrawTextExA returns the text height");
    {
        uint32_t via_drawtext = region_hash(c);
        clear_canvas(c.bits);
        G32(TextOutA, 5, c.dc, 10u, 10u, put_string(g_scratch + 0x1E200, "Hello World"), 11u);
        CHECK(via_drawtext == region_hash(c), "DrawTextExA (left, top) and TextOutA draw the same pixels: one rasteriser");
    }

    clear_canvas(c.bits);
    CHECK(draw_text(c, "Hello World", 20, 5, 120, 60, DT_CALC) == (uint32_t)line_h, "DT_CALCRECT returns the height");
    CHECK((int)rd(rc) == 20 && (int)rd(rc + 4) == 5 && (int)rd(rc + 8) == 20 + text_w && (int)rd(rc + 12) == 5 + line_h,
          "DT_CALCRECT rewrites the guest RECT to the text's extent (%d,%d,%d,%d)", (int)rd(rc), (int)rd(rc + 4), (int)rd(rc + 8), (int)rd(rc + 12));
    CHECK(ink_in(c, 0, 0, CW, CH).ink == 0, "DT_CALCRECT draws nothing");

    draw_text(c, "Hello World", 20, 5, 120, 60, DT_C);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink > 0 && abs((k.x0 + k.x1) / 2 - 70) <= 3, "DT_CENTER centres the line in the rectangle (ink %d..%d, centre 70)", k.x0, k.x1);
    clear_canvas(c.bits);
    draw_text(c, "Hello World", 20, 5, 120, 60, DT_R);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink > 0 && k.x1 <= 119 && k.x1 >= 115, "DT_RIGHT puts the line against the right edge (ink ends at %d)", k.x1);

    clear_canvas(c.bits);
    draw_text(c, "Hello World", 20, 10, 150, 70, DT_C | DT_VC | DT_SL);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink > 0 && abs((k.y0 + k.y1) / 2 - 40) <= line_h / 2, "DT_VCENTER | DT_SINGLELINE centres vertically (ink rows %d..%d around 40)", k.y0, k.y1);
    clear_canvas(c.bits);
    draw_text(c, "Hello World", 20, 10, 150, 70, DT_C | DT_VC);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink > 0 && k.y0 < 10 + line_h, "DT_VCENTER without DT_SINGLELINE is ignored, as Win32 does");

    clear_canvas(c.bits);
    draw_text(c, "one two three four five six seven", 10, 10, 70, 78, DT_WB | DT_CALC);
    lines = ((int)rd(rc + 12) - (int)rd(rc + 4)) / line_h;
    CHECK(lines >= 3 && (int)rd(rc + 8) - (int)rd(rc) <= 60, "DT_WORDBREAK | DT_CALCRECT wraps into several lines inside the width (%d lines, %d wide)", lines, (int)rd(rc + 8) - (int)rd(rc));
    draw_text(c, "one two three four five six seven", 10, 10, 70, 78, DT_WB);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink > 0 && k.x0 >= 10 && k.x1 < 70 && k.y1 - k.y0 > 2 * line_h, "DT_WORDBREAK draws the wrapped lines inside the rectangle (x %d..%d, y %d..%d)", k.x0, k.x1, k.y0, k.y1);
    clear_canvas(c.bits);
    draw_text(c, "first\nsecond", 10, 10, 190, 70, 0);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.y1 - k.y0 > line_h, "a line feed starts a new line without DT_WORDBREAK (rows %d..%d)", k.y0, k.y1);

    clear_canvas(c.bits);
    draw_text(c, "Hello World Hello World", 20, 20, 50, 30, 0);
    CHECK(ink_in(c, 0, 0, CW, 20).ink == 0 && ink_in(c, 0, 20, 20, CH).ink == 0 && ink_in(c, 50, 0, CW, CH).ink == 0 && ink_in(c, 0, 30, CW, CH).ink == 0 &&
              ink_in(c, 20, 20, 50, 30).ink > 0,
          "the rectangle clips the text");
    clear_canvas(c.bits);
    draw_text(c, "Hello World Hello World", 20, 20, 50, 30, DT_NOCLIP_);
    CHECK(ink_in(c, 50, 0, CW, CH).ink > 0, "DT_NOCLIP lets it run past the rectangle");

    clear_canvas(c.bits);
    draw_text(c, "A&B && C", 10, 10, 190, 70, 0);
    {
        uint32_t with_prefix = region_hash(c);
        clear_canvas(c.bits);
        draw_text(c, "AB & C", 10, 10, 190, 70, 0x800);
        CHECK(with_prefix == region_hash(c), "the prefix character is consumed unless DT_NOPREFIX");
    }

    G32(SetBkMode, 2, c.dc, 2u);
    G32(SetBkColor, 2, c.dc, 0x00FF00u);
    clear_canvas(c.bits);
    draw_text(c, "Hi", 10, 10, 190, 70, 0);
    CHECK(px(c, 10, 10) == 0x07E0 || px(c, 11, 10) == 0x07E0, "opaque mode paints the background colour behind the text (%04X)", px(c, 10, 10));
    CHECK(px(c, 150, 60) == WHITE16, "and only the text's cell");

    {
        uint32_t edge = set_rect(g_scratch + 0x1F200, 100, 40, 140, 70);
        clear_canvas(c.bits);
        CHECK(U32(DrawEdge, 4, c.dc, edge, 0xAu, 0x200Fu) == 1, "DrawEdge");
        CHECK((int)rd(edge) == 102 && (int)rd(edge + 4) == 42 && (int)rd(edge + 8) == 138 && (int)rd(edge + 12) == 68,
              "BF_ADJUST shrinks the rectangle by the sunken edge's two pixels");
        CHECK(px(c, 100, 40) == 0x8410 && px(c, 139, 69) == WHITE16 && px(c, 120, 55) == WHITE16,
              "the sunken edge is dark on the top left, light on the bottom right, and the middle is left alone without BF_MIDDLE (%04X %04X %04X)", px(c, 100, 40), px(c, 139, 69), px(c, 120, 55));
    }

    {
        uint32_t edge = set_rect(g_scratch + 0x1F200, 100, 40, 140, 70);
        U32(DrawEdge, 4, c.dc, edge, 0x5u, 0x080Fu);
        CHECK(px(c, 120, 55) == 0xC618 && (int)rd(edge) == 100, "BF_MIDDLE fills with the button face and, without BF_ADJUST, the rectangle is unchanged");
    }

    free_canvas(c);
    G32(DeleteObject, 1, font);
}

static void test_text_codepages(void) {
    float scale = lx_text_scale(-16);
    CHECK(lx_text_advance(scale, 0xE9, 0) > 0 && lx_text_advance(scale, 0xF1, 0) > 0, "the face has the Latin-1 letters Spanish and Portuguese need");
    lx_text_set_codepage(1251);
    CHECK(lx_text_advance(scale, 0xC6, 0) > lx_text_advance(scale, 'i', 0), "code page 1251 maps 0xC6 to the Cyrillic ZHE, a wide glyph");
    lx_text_set_codepage(1252);
    CHECK(lx_text_scale(0) > 0 && lx_text_scale(12) > 0 && lx_text_scale(-12) > 0, "GDI heights resolve to a scale");
}

/* CDraw's lines, as the console's BONES draws the physics boxes: the selected pen, one pixel wide, the last point left out. */
static void test_lines(void) {
    canvas_t c = make_canvas(g_scratch + 0x20000);
    const uint32_t red = G32(CreatePen, 3, 0u, 1u, 0x0000FFu), old = G32(SelectObject, 2, c.dc, red);
    ink_t k;
    CHECK(G32(MoveToEx, 4, c.dc, 10u, 20u, 0u) == 1 && G32(LineTo, 3, c.dc, 60u, 20u) == 1, "MoveToEx and LineTo on a DIB section");
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink == 50 && k.x0 == 10 && k.x1 == 59 && k.y0 == 20 && k.y1 == 20 && px(c, 10, 20) == RED16,
          "a horizontal line of 50 red pixels, its end left out (%d from %d to %d)", k.ink, k.x0, k.x1);
    clear_canvas(c.bits);
    G32(LineTo, 3, c.dc, 60u, 70u);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink == 50 && k.x0 == 60 && k.x1 == 60 && k.y0 == 20 && k.y1 == 69, "the next line starts where the last ended (%d)", k.ink);
    clear_canvas(c.bits);
    G32(MoveToEx, 4, c.dc, 0u, 0u, 0u);
    G32(LineTo, 3, c.dc, 30u, 30u);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink == 30 && k.x0 == 0 && k.y0 == 0 && k.x1 == 29 && k.y1 == 29, "a diagonal (%d)", k.ink);
    clear_canvas(c.bits);
    G32(MoveToEx, 4, c.dc, (uint32_t)-50, (uint32_t)-50, 0u);
    G32(LineTo, 3, c.dc, 250u, 250u);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink == 80 && k.x0 == 0 && k.y1 == 79, "a line past the bitmap is clipped to it (%d)", k.ink);
    clear_canvas(c.bits);
    G32(MoveToEx, 4, c.dc, (uint32_t)-2000000000, 10u, 0u);
    G32(LineTo, 3, c.dc, 2000000000u, 10u);
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(k.ink == CW && k.y0 == 10 && k.y1 == 10, "a line from far outside is cut to the bitmap before it is walked (%d)", k.ink);
    clear_canvas(c.bits);
    {
        const uint32_t null_pen = G32(GetStockObject, 1, 8u);
        G32(SelectObject, 2, c.dc, null_pen);
    }
    G32(MoveToEx, 4, c.dc, 0u, 0u, 0u);
    G32(LineTo, 3, c.dc, 100u, 50u);
    CHECK(ink_in(c, 0, 0, CW, CH).ink == 0, "the null pen draws nothing");
    G32(SelectObject, 2, c.dc, old);
    G32(DeleteObject, 1, red);
    free_canvas(c);
}

static int s_loc_active;
static int loc_active(void) { return s_loc_active; }

/* LOC's TextOutA (CGameWnd::DrawBackground) draws white over a black shadow whatever the DC holds, then leaves the DC as it was. */
static void test_loc_text(void) {
    canvas_t c = make_canvas(g_scratch + 0x18000);
    uint16_t* bits = (uint16_t*)gm_ptr_checked(c.bits, CW * CH * 2, 1);
    int white = 0, shadow = 0, backing = 0;
    for (int i = 0; i < CW * CH; i++) bits[i] = GREY16;
    G32(SetBkMode, 2, c.dc, 2u);
    G32(SetBkColor, 2, c.dc, 0x00FF00u);
    G32(SetTextColor, 2, c.dc, 0u);
    lx_gdi_set_text_boost(loc_active);
    s_loc_active = 1;
    CHECK(G32(TextOutA, 5, c.dc, 4u, 4u, put_string(g_scratch + 0x1E200, "Location 12 34"), 14u) == 1, "LOC's TextOutA");
    s_loc_active = 0;
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < CW; x++) {
            white += px(c, x, y) == WHITE16;
            shadow += px(c, x, y) == 0;
            backing += px(c, x, y) == GREEN16;
        }
    CHECK(white >= 20 && shadow >= 10 && backing == 0,
          "LOC is white text over a black shadow on a transparent background (%d white, %d shadow, %d opaque pixels)", white, shadow, backing);
    G32(TextOutA, 5, c.dc, 4u, 40u, put_string(g_scratch + 0x1E200, "Hi"), 2u);
    backing = 0;
    for (int y = 36; y < CH; y++)
        for (int x = 0; x < CW; x++) backing += px(c, x, y) == GREEN16;
    CHECK(backing > 0, "the DC keeps its own opaque mode after LOC (%d background pixels)", backing);
    lx_gdi_set_text_boost(NULL);
    free_canvas(c);
}

static int s_game_text;
static int game_text(void) { return s_game_text; }

/* The game's gameplay text is kept apart as well (text_layer.h), so the HUD drawn at the window's size can sit under it: only the
 * pixels the text wrote, the picture under the rest of its box untouched. The game's font is aliased (gt_host_make_aliased). */
static void test_text_layer(void) {
    const uint32_t font = G32(CreateFontA, 14, 0xFFFFFFF0u, 0u, 0u, 0u, 400u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, put_string(g_scratch + 0x1E000, "Arial"));
    const uint32_t aliased = lx_gdi_font_aliased(font);
    canvas_t c = make_canvas(g_scratch + 0x18000);
    uint16_t* bits = (uint16_t*)gm_ptr_checked(c.bits, CW * CH * 2, 1);
    static uint32_t rgba[CW * CH];
    static uint32_t expand_table[65536];
    tl_view_t v;
    int red = 0, grey = 0, marker = 0, kept = 0, outside = 0;
    for (int i = 0; i < CW * CH; i++) bits[i] = GREY16;
    for (uint32_t p = 0; p < 65536u; p++) expand_table[p] = p;
    tl_frame_end();
    G32(SelectObject, 2, c.dc, aliased);
    G32(SetBkMode, 2, c.dc, 1u);
    G32(SetTextColor, 2, c.dc, 0x0000FFu);
    lx_gdi_set_text_layer(game_text);
    G32(TextOutA, 5, c.dc, 20u, 20u, put_string(g_scratch + 0x1E200, "Hi"), 2u);
    CHECK(!tl_current(&v), "text drawn while the game is not drawing its gameplay text stays out of the layer");
    for (int i = 0; i < CW * CH; i++) bits[i] = GREY16;
    s_game_text = 1;
    CHECK(G32(TextOutA, 5, c.dc, 20u, 20u, put_string(g_scratch + 0x1E200, "Hi"), 2u) == 1, "the game's TextOutA");
    s_game_text = 0;
    for (int i = 0; i < CW * CH; i++) {
        red += bits[i] == RED16;
        grey += bits[i] == GREY16;
        marker += bits[i] == TL_MARKER;
    }
    CHECK(red > 10 && marker == 0 && red + grey == CW * CH,
          "the surface holds the text over the picture it had, no capture marker left (%d red, %d grey, %d marker)", red, grey, marker);
    CHECK(tl_current(&v) && v.w == CW && v.h == CH && v.dirty.left >= 0 && v.dirty.right <= CW && v.dirty.left < 20 + 2 &&
              v.dirty.top < 22 && v.dirty.bottom > 20,
          "the layer is the surface's size and its dirty box holds the text (%ld,%ld..%ld,%ld)", v.dirty.left, v.dirty.top,
          v.dirty.right, v.dirty.bottom);
    if (tl_current(&v)) {
        const size_t w = (size_t)(v.dirty.right - v.dirty.left);
        tl_expand(&v.dirty, expand_table, rgba, w);
        for (long y = v.dirty.top; y < v.dirty.bottom; y++)
            for (long x = v.dirty.left; x < v.dirty.right; x++) {
                const uint32_t p = rgba[(size_t)(y - v.dirty.top) * w + (size_t)(x - v.dirty.left)];
                const uint16_t s = bits[y * CW + x];
                if (p >> 24) kept += (p & 0xFFFFu) == s && s == RED16;
                else outside += s != GREY16;
            }
    }
    CHECK(kept == red && outside == 0, "the layer holds exactly the text's pixels and nothing of the picture (%d of %d, %d wrong)", kept,
          red, outside);
    tl_frame_end();
    CHECK(!tl_current(&v), "the next frame starts with no text");
    {
        const unsigned first = v.version;
        s_game_text = 1;
        for (int i = 0; i < CW * CH; i++) bits[i] = GREY16;
        G32(TextOutA, 5, c.dc, 20u, 20u, put_string(g_scratch + 0x1E200, "Hi"), 2u);
        CHECK(tl_current(&v) && v.version == first, "the same line in the next frame keeps the layer's version: nothing is uploaded again");
        tl_frame_end();
        for (int i = 0; i < CW * CH; i++) bits[i] = GREY16;
        G32(TextOutA, 5, c.dc, 20u, 20u, put_string(g_scratch + 0x1E200, "Ho"), 2u);
        CHECK(tl_current(&v) && v.version != first, "another line is a new version");
        s_game_text = 0;
        tl_frame_end();
    }
    lx_gdi_set_text_layer(NULL);
    free_canvas(c);
    G32(DeleteObject, 1, aliased);
    G32(DeleteObject, 1, font);
}

/* A box around an earlier one: its row is claimed in two runs, either side of what the earlier box has already settled. */
static void test_text_layer_split_runs(void) {
    enum { SW = 256, SH = 8, INK = 0x1234, BACK = 0x07E0 };
    static uint16_t surface[SW * SH];
    static const int k_ink[] = { 83, 99, 100, 116, 117, 189 };
    const tl_rect_t inner = { 100, 3, 117, 4 }, outer = { 83, 3, 190, 4 };
    int wrong = 0;
    tl_frame_end();
    for (int i = 0; i < SW * SH; i++) surface[i] = BACK;
    CHECK(tl_claim((uint8_t*)surface, SW * 2, SW, SH, &inner) && tl_claim((uint8_t*)surface, SW * 2, SW, SH, &outer),
          "both boxes are claimed");
    for (size_t i = 0; i < sizeof k_ink / sizeof k_ink[0]; i++) surface[3 * SW + k_ink[i]] = INK;
    tl_settle((const uint8_t*)surface);
    for (int x = 0; x < SW; x++) {
        int ink = 0;
        for (size_t i = 0; i < sizeof k_ink / sizeof k_ink[0]; i++) ink |= x == k_ink[i];
        wrong += surface[3 * SW + x] != (ink ? INK : BACK);
    }
    CHECK(wrong == 0, "the picture is back across both runs, at their ends too (%d wrong)", wrong);
    tl_frame_end();
}

/* A claimed box is restored pixel by pixel whatever its width, offset or ink: the marker runs are put back eight at a time and
 * the rest one by one, and the layer keeps exactly the ink. */
static void test_text_layer_settle_runs(void) {
    enum { SW = 256, SH = 64, CASES = 400 };
    static uint16_t surface[SW * SH], original[SW * SH];
    static uint32_t out[SW * SH], table[65536];
    unsigned seed = 12345u;
    int wrong_restore = 0, wrong_ink = 0, wrong_layer = 0, claimed = 0;
    for (uint32_t p = 0; p < 65536u; p++) table[p] = p;
    for (int c = 0; c < CASES; c++) {
        tl_rect_t box;
        tl_view_t v;
        uint8_t ink[SW * SH];
        unsigned density;
        tl_frame_end();
        seed = seed * 1664525u + 1013904223u;
        box.left = (long)((seed >> 8) % 100u);
        box.right = box.left + 1 + (long)((seed >> 16) % 120u);
        seed = seed * 1664525u + 1013904223u;
        box.top = (long)((seed >> 8) % 30u);
        box.bottom = box.top + 1 + (long)((seed >> 16) % 14u);
        density = (seed >> 24) % 5u;
        for (int i = 0; i < SW * SH; i++) {
            surface[i] = (uint16_t)(i * 2654435761u >> 11);
            if (surface[i] == TL_MARKER) surface[i] ^= 1u;
        }
        memcpy(original, surface, sizeof surface);
        if (!tl_claim((uint8_t*)surface, SW * 2, SW, SH, &box)) continue;
        claimed++;
        memset(ink, 0, sizeof ink);
        for (long y = box.top; y < box.bottom; y++)
            for (long x = box.left; x < box.right; x++) {
                seed = seed * 1664525u + 1013904223u;
                if (density && (seed >> 16) % 8u < density) {
                    uint16_t px = (uint16_t)(seed >> 3);
                    if (px == TL_MARKER) px ^= 1u;
                    if (px == original[y * SW + x]) px ^= 2u;
                    if (px == TL_MARKER) px ^= 4u;
                    surface[y * SW + x] = px;
                    ink[y * SW + x] = 1;
                }
            }
        tl_settle((const uint8_t*)surface);
        for (int y = 0; y < SH; y++)
            for (int x = 0; x < SW; x++) {
                const int inside = x >= box.left && x < box.right && y >= box.top && y < box.bottom;
                if (inside && ink[y * SW + x]) wrong_ink += surface[y * SW + x] == original[y * SW + x];
                else wrong_restore += surface[y * SW + x] != original[y * SW + x];
            }
        if (density && tl_current(&v)) {
            const size_t w = (size_t)(v.dirty.right - v.dirty.left);
            tl_expand(&v.dirty, table, out, w);
            for (long y = v.dirty.top; y < v.dirty.bottom; y++)
                for (long x = v.dirty.left; x < v.dirty.right; x++) {
                    const uint32_t px = out[(size_t)(y - v.dirty.top) * w + (size_t)(x - v.dirty.left)];
                    const int has = (px >> 24) != 0;
                    if (has != (ink[y * SW + x] != 0)) wrong_layer++;
                }
        }
    }
    tl_frame_end();
    CHECK(claimed > CASES / 2, "the settle cases claim their boxes (%d of %d)", claimed, CASES);
    CHECK(wrong_restore == 0, "every pixel that is not ink is back as it was (%d wrong)", wrong_restore);
    CHECK(wrong_ink == 0, "every ink pixel keeps what the draw wrote (%d wrong)", wrong_ink);
    CHECK(wrong_layer == 0, "the layer holds exactly the ink (%d wrong)", wrong_layer);
}

static struct {
    const uint8_t* bits;
    int32_t box[4];
    int calls, anywhere;
} s_sink;

static void record_draw(const uint8_t* bits, const int32_t* box) {
    s_sink.bits = bits;
    s_sink.calls++;
    if (box) memcpy(s_sink.box, box, sizeof s_sink.box);
    else s_sink.anywhere++;
}

/* A render target under the text overlay captures only what each GDI write announces: every pixel it changes is inside. */
static void test_draw_sink(void) {
    const uint32_t font = G32(CreateFontA, 14, 0xFFFFFFE0u, 0u, 0u, 0u, 700u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, put_string(g_scratch + 0x1E000, "Arial"));
    canvas_t c = make_canvas(g_scratch + 0x18000);
    const uint8_t* top = (const uint8_t*)gm_ptr_checked(c.bits, CW * CH * 2, 1);
    uint32_t rect = g_scratch + 0x1F000;
    const int32_t fill[4] = { 30, 40, 50, 45 };
    ink_t k;
    memset(&s_sink, 0, sizeof s_sink);
    lx_gdi_set_draw_sink(record_draw);
    G32(SelectObject, 2, c.dc, font);
    G32(SetBkMode, 2, c.dc, 1u);
    G32(SetTextColor, 2, c.dc, 0x0000FFu);
    G32(OffsetWindowOrgEx, 4, c.dc, 5u, 3u, 0u);
    CHECK(G32(TextOutA, 5, c.dc, 20u, 20u, put_string(g_scratch + 0x1E200, "Wg|"), 3u) == 1, "TextOutA with a sink");
    k = ink_in(c, 0, 0, CW, CH);
    CHECK(s_sink.calls == 1 && !s_sink.anywhere && s_sink.bits == top && k.ink > 10 && k.x0 >= s_sink.box[0] &&
              k.x1 < s_sink.box[2] && k.y0 >= s_sink.box[1] && k.y1 < s_sink.box[3],
          "TextOutA announces the surface box it draws in before drawing (ink %d,%d..%d,%d inside %d,%d..%d,%d)", k.x0, k.y0,
          k.x1, k.y1, s_sink.box[0], s_sink.box[1], s_sink.box[2], s_sink.box[3]);
    G32(OffsetWindowOrgEx, 4, c.dc, (uint32_t)-5, (uint32_t)-3, 0u);
    gp_copy_out(rect, fill, sizeof fill);
    U32(FillRect, 3, c.dc, rect, G32(GetStockObject, 1, 4u));
    CHECK(s_sink.calls == 2 && !s_sink.anywhere && !memcmp(s_sink.box, fill, sizeof fill), "FillRect announces its rectangle");
    G32(MoveToEx, 4, c.dc, 0u, 0u, 0u);
    G32(LineTo, 3, c.dc, 10u, 10u);
    CHECK(s_sink.calls == 3 && s_sink.anywhere == 1, "a line may draw anywhere on the surface");
    G32(SetTextAlign, 2, c.dc, 6u);
    G32(TextOutA, 5, c.dc, 200u, 100u, put_string(g_scratch + 0x1E200, "centred"), 7u);
    CHECK(s_sink.calls == 4 && s_sink.anywhere == 2, "centred text has no box of its own");
    lx_gdi_set_draw_sink(NULL);
    free_canvas(c);
    G32(DeleteObject, 1, font);
}

/* A render target captures a box when it is announced, over whatever an earlier frame left there. */
static struct {
    uint16_t* bits;
    uint8_t done[CW * CH];
} s_capture;

static void capture_draw(const uint8_t* bits, const int32_t* box) {
    (void)bits;
    if (!box) return;
    for (int y = box[1] < 0 ? 0 : box[1]; y < box[3] && y < CH; y++)
        for (int x = box[0] < 0 ? 0 : box[0]; x < box[2] && x < CW; x++) {
            if (s_capture.done[y * CW + x]) continue;
            s_capture.done[y * CW + x] = 1;
            s_capture.bits[y * CW + x] = TL_MARKER;
        }
}

static int prompt_line(uint32_t hdc, int x, int y, uint32_t text, int count) {
    (void)text;
    (void)count;
    lx_gdi_text_box(hdc, x - 4, y - 4, x + 60, y + 40);
    lx_gdi_text_out(hdc, x, y, "Hi", 2);
    return 1;
}

static void test_text_layer_after_capture(void) {
    const uint32_t font = G32(CreateFontA, 14, 0xFFFFFFF0u, 0u, 0u, 0u, 400u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, put_string(g_scratch + 0x1E000, "Arial"));
    const uint32_t aliased = lx_gdi_font_aliased(font);
    canvas_t c = make_canvas(g_scratch + 0x18000);
    s_capture.bits = (uint16_t*)gm_ptr_checked(c.bits, CW * CH * 2, 1);
    G32(SelectObject, 2, c.dc, aliased);
    G32(SetBkMode, 2, c.dc, 1u);
    G32(SetTextColor, 2, c.dc, 0x0000FFu);
    lx_gdi_set_text_layer(game_text);
    lx_gdi_set_draw_sink(capture_draw);
    s_game_text = 1;
    for (int prompt = 0; prompt < 2; prompt++) {
        int red = 0, stale = 0;
        lx_gdi_set_text_hook(prompt ? prompt_line : NULL);
        memset(s_capture.done, 0, sizeof s_capture.done);
        for (int i = 0; i < CW * CH; i++) s_capture.bits[i] = GREY16;
        G32(TextOutA, 5, c.dc, 20u, 20u, put_string(g_scratch + 0x1E200, "Hi"), 2u);
        for (int i = 0; i < CW * CH; i++) {
            red += s_capture.bits[i] == RED16;
            stale += s_capture.done[i] && s_capture.bits[i] == GREY16;
        }
        CHECK(red > 10 && !stale, "%s leaves the captured box unwritten around its text, not what the surface held before (%d red, %d stale)",
              prompt ? "a prompt" : "TextOutA", red, stale);
        tl_frame_end();
    }
    s_game_text = 0;
    lx_gdi_set_text_hook(NULL);
    lx_gdi_set_draw_sink(NULL);
    lx_gdi_set_text_layer(NULL);
    free_canvas(c);
    G32(DeleteObject, 1, aliased);
    G32(DeleteObject, 1, font);
}

/* The gameplay text font (0x0050E750) as lift116 builds it: GetDC(NULL), SelectObject, one GetTextExtentPointA per character
 * 0x20..0xFE into the same stack SIZE, ReleaseDC(NULL). A context that failed left every width at whatever the SIZE held, and
 * the word wrap (0x0050E8C0) then started a line per character until its 28-line table overran the caller's frame. */
static void test_screen_dc_measures_the_text_font(void) {
    const uint32_t stale = 0x012FF9E8u, size = g_scratch + 0x1E300, ch = g_scratch + 0x1E310;
    uint32_t font = G32(CreateFontA, 14, 15u, 0u, 0u, 0u, 400u, 0u, 0u, 0u, 0u, 0u, 2u, 0u, 0u, put_string(g_scratch + 0x1E320, "Arial"));
    uint32_t dc = U32(GetDC, 1, 0u), old, widest = 0, narrowest = 0xFFFFFFFFu, tallest = 0;
    int unmeasured = 0;
    CHECK(dc != 0 && dc < 0x01000000u, "GetDC(NULL) returns the screen's context (0x%08X)", dc);
    old = G32(SelectObject, 2, dc, font);
    CHECK(old != 0, "the font is selected into the screen's context");
    for (uint32_t c = 0x20; c < 0xFF; c++) {
        uint32_t stale_size[2] = { stale, stale };
        gp_copy_out(size, stale_size, sizeof stale_size);
        gp_copy_out(ch, &c, 1);
        if (!G32(GetTextExtentPointA, 4, dc, ch, 1u, size) || rd(size) == stale) {
            unmeasured++;
            continue;
        }
        if (rd(size) > widest) widest = rd(size);
        if (rd(size) < narrowest) narrowest = rd(size);
        if (rd(size + 4) > tallest) tallest = rd(size + 4);
    }
    CHECK(!unmeasured, "every character 0x20..0xFE is measured (%d left stale)", unmeasured);
    CHECK(narrowest > 0 && widest < 64 && tallest > 0 && tallest < 64,
          "the advances are a 15 px font's (%u..%u px wide, %u px tall), far below an 800 px line", narrowest, widest, tallest);
    CHECK(G32(TextOutA, 5, dc, 0u, 0u, put_string(g_scratch + 0x1E340, "x"), 1u) == 0, "the screen's context does not draw");
    G32(SelectObject, 2, dc, old);
    CHECK(U32(ReleaseDC, 2, 0u, dc) == 1, "ReleaseDC(NULL) releases it");
    CHECK(U32(ReleaseDC, 2, 0u, dc) == 0, "a released screen context is stale");
    G32(DeleteObject, 1, font);
}

typedef struct {
    unsigned n;
    uint32_t sum;
} coverage_t;

static void sum_coverage(void* ctx, int x, int y, int c) {
    coverage_t* k = (coverage_t*)ctx;
    k->n++;
    k->sum += (uint32_t)(x * 31 + y * 17 + 1) * (uint32_t)c;
}

/* A glyph is rasterised once per size: the cached coverage is the first draw's, pixel for pixel, and a full table
 * starts over. */
static void test_glyph_cache(void) {
    const float scale = lx_text_scale(-24);
    lx_text_cache_stats_t st;
    coverage_t a = { 0, 0 }, b = { 0, 0 }, small = { 0, 0 }, again = { 0, 0 };
    int adv1, adv2;
    lx_text_cache_reset();
    lx_text_unicode_glyph(scale, 'W', 10, 30, sum_coverage, &a);
    lx_text_cache_stats(&st);
    CHECK(a.n > 20 && st.misses == 1 && st.hits == 0 && st.bytes > 0, "a first draw rasterises (%u pixels, %llu bytes)", a.n,
          (unsigned long long)st.bytes);
    lx_text_unicode_glyph(scale, 'W', 10, 30, sum_coverage, &b);
    lx_text_cache_stats(&st);
    CHECK(b.n == a.n && b.sum == a.sum && st.hits == 1 && st.misses == 1, "a second is the cached coverage, pixel for pixel");
    adv1 = lx_text_unicode_advance(scale, 'W');
    adv2 = lx_text_unicode_advance(scale, 'W');
    lx_text_cache_stats(&st);
    CHECK(adv1 > 0 && adv1 == adv2 && st.hits == 2 && st.misses == 2, "an advance is measured once (%d)", adv1);
    lx_text_unicode_glyph(lx_text_scale(-12), 'W', 10, 30, sum_coverage, &small);
    lx_text_cache_stats(&st);
    CHECK(small.n > 0 && small.n < a.n && st.misses == 3, "another size is another glyph");
    for (int px = 8; px < 308; px++)
        for (int cp = 'A'; cp <= 'Z'; cp++) lx_text_unicode_advance(lx_text_scale(-px), cp);
    lx_text_cache_stats(&st);
    CHECK(st.flushes >= 1, "a full table starts over (%llu times)", (unsigned long long)st.flushes);
    lx_text_unicode_glyph(scale, 'W', 10, 30, sum_coverage, &again);
    CHECK(again.n == a.n && again.sum == a.sum, "and draws the same pixels after it");
    lx_text_cache_reset();
}

int main(void) {
    if (!harness_start()) return 2;
    make_window();
    test_window_dc();
    test_objects();
    test_dib_and_blit();
    test_paint();
    test_text();
    test_text_codepages();
    test_screen_dc_measures_the_text_font();
    test_loc_text();
    test_text_layer();
    test_text_layer_settle_runs();
    test_text_layer_split_runs();
    test_draw_sink();
    test_text_layer_after_capture();
    test_lines();
    test_glyph_cache();
    harness_stop();
    printf("linux_gdi_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
