/* game_text.c on the 64-bit host: its fonts, guest memory and screen size. */
#ifndef JPT_LINUX_GAME_TEXT_H
#define JPT_LINUX_GAME_TEXT_H

void lx_game_text_install(void);
/* The game is drawing its gameplay text (game_text_drawing). */
int lx_game_text_drawing(void);

#endif
