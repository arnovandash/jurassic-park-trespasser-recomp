/* A guest text overlay for the host's prompts (tutorial_prompts.c): CTextOverlay's find and add, the text layout, the raster
 * and a draw like the game's (each line's shadow, then its colour, through TextOutA), at the English 1.16 addresses. */
#ifndef LINUX_FAKE_TEXT_H
#define LINUX_FAKE_TEXT_H

#include <stdint.h>

typedef struct {
    int lines, text_calls;
    int min_x, min_y, max_x, max_y; /* the lines' anchors */
} fake_draw_t;

/* After the guest window, the thunks, the HLE and an attached guest thread; adds the fake functions to the call spine. */
int fake_text_start(int width, int height);
void fake_text_raster(int width, int height);
/* Moves the game's clock and drops the entries whose time is over, as the game's overlay does each frame. */
void fake_text_tick(float seconds);
/* An entry as the game adds its own; 0 on failure. */
uint32_t fake_text_add(const char* text, uint32_t category);
int fake_text_count(uint32_t category);
/* Draws the entry of a category into a raster-sized XRGB surface cleared to black; the pixels, NULL when there is none. */
const uint32_t* fake_text_draw(uint32_t category, fake_draw_t* out);
void fake_text_stop(void);

#endif
