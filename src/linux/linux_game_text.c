#include "linux_game_text.h"

#include "game_text_platform.h"
#include "guest_memory.h"
#include "linux_gdi32.h"
#include "linux_screen.h"

void gt_host_make_aliased(uint32_t font) {
    const uint32_t old = MEM32(font + FONT_HFONT), aliased = old ? lx_gdi_font_aliased(old) : 0;
    int tallest = 0;
    if (!aliased) return;
    for (int c = FONT_FIRST_CHAR; c < FONT_END_CHAR; c++) {
        int width = 0, height = 0;
        lx_gdi_font_extent(aliased, (unsigned char)c, &width, &height);
        MEM32(font + FONT_WIDTHS + (uint32_t)(c - FONT_FIRST_CHAR) * 4) = (uint32_t)width;
        if (height > tallest) tallest = height;
    }
    MEM32(font + FONT_TALLEST) = (uint32_t)tallest;
    MEM32(font + FONT_HFONT) = aliased;
    lx_gdi_delete_object(old);
}

uint32_t gt_host_char_width(uint32_t hfont, unsigned char c) { return (uint32_t)lx_gdi_font_char_width(hfont, c); }

void gt_host_screen_size(int* width, int* height) {
    const lx_display_mode_t mode = lx_screen_mode();
    *width = mode.width;
    *height = mode.height;
}

uint32_t gt_host_high_text(uint32_t text) {
    int high = 0;
    for (uint32_t n = 0; n < TEXT_SCAN_MAX; n++) {
        const unsigned char* c;
        if ((n == 0 || ((text + n) & (GM_PAGE - 1)) == 0) && !gm_ptr_checked(text + n, 1, 0)) return 0;
        c = (const unsigned char*)ADDR(text + n);
        if (!*c) return high ? n : 0;
        if (*c >= 0x80) high = 1;
    }
    return 0;
}

uint8_t* gt_host_text_blob(uint32_t out, size_t cap) { return (uint8_t*)gm_ptr_checked(out, (uint32_t)cap, 1); }

void lx_game_text_install(void) { game_text_install(); }

int lx_game_text_drawing(void) { return game_text_drawing(); }
