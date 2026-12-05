/* What game_text.c needs from the host: GDI fonts, guest text memory and the screen's size. Inline on Windows x86; the
 * 64-bit host's are in src/linux/linux_game_text.c. */
#ifndef JPT_GAME_TEXT_PLATFORM_H
#define JPT_GAME_TEXT_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#include "guest_abi.h"
#include "guest_va.h"
#include "tutorial_prompts.h"

/* The game's font class: its HFONT, tallest glyph and the advance widths of FONT_FIRST_CHAR..FONT_END_CHAR - 1. */
#define FONT_HFONT 0x00u
#define FONT_TALLEST 0x0Cu
#define FONT_WIDTHS 0x90u
#define FONT_WIDTH_BASE 0x10u
#define FONT_FIRST_CHAR 0x20
#define FONT_END_CHAR 0xFF
#define TEXT_SCAN_MAX 0x10000u

void game_text_install(void);
int game_text_drawing(void);

#ifndef JPT_NATIVE32
/* Replaces the font with a non-antialiased copy and measures its widths again. */
void gt_host_make_aliased(uint32_t font);
uint32_t gt_host_char_width(uint32_t hfont, unsigned char c);
void gt_host_screen_size(int* width, int* height);
/* The length of a text holding a byte above 0x7F; 0 otherwise. */
uint32_t gt_host_high_text(uint32_t text);
uint8_t* gt_host_text_blob(uint32_t out, size_t cap);
#else
#include <string.h>

#include "host.h"

static inline void gt_host_screen_size(int* width, int* height) { window_host_display_size(width, height); }
static inline uint32_t gt_host_high_text(uint32_t text) {
    const unsigned char* s = (const unsigned char*)ADDR(text);
    for (uint32_t i = 0; i < TEXT_SCAN_MAX && s[i]; i++)
        if (s[i] >= 0x80) return (uint32_t)strlen((const char*)s);
    return 0;
}
static inline uint8_t* gt_host_text_blob(uint32_t out, size_t cap) {
    (void)cap;
    return (uint8_t*)ADDR(out);
}
#endif

#endif
