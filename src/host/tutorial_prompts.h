/* Glyphs in the game's text overlay (tutorial_prompts.c). */
#ifndef TUTORIAL_PROMPTS_H
#define TUTORIAL_PROMPTS_H

#include <stdint.h>

#ifdef JPT_NATIVE32
#include "host.h"
typedef HDC tp_dc_t;
#else
#include "guest_abi.h"
typedef uint32_t tp_dc_t;
#endif

/* From the overlay's text draw (0x0050EAF0, font in ecx, laid-out text at [esp + 4]): 1 when the text had prompts and
 * was drawn through lifted with them, 0 when the caller draws it unchanged. */
int tutorial_prompts_draw(recomp_func_t lifted);
/* From TextOutA while such a text is drawn (text is its guest address): 1 when this line was drawn here. */
int tutorial_prompts_textout(tp_dc_t dc, int x, int y, uint32_t text, int count);
/* Forgets the cached layouts and frees their host objects: the guest they point into is going. */
void tutorial_prompts_reset(void);
/* The controls card in the game's text overlay. Guest thread, gameplay only. */
void tutorial_prompts_show_card(void);
void tutorial_prompts_hide_card(void);
int tutorial_prompts_card_shown(void);
/* The one-line hint naming the controls card's button; 1 when it was shown. */
int tutorial_prompts_hint(void);
/* Memory reads only: the controls card is up; a gameplay or host prompt sits in the HUD's part of the picture
 * (compass_policy.h's cp_text_kind: voice subtitles at the bottom do not count). */
void tutorial_prompts_overlay_state(int* card, int* game_text);

#endif
