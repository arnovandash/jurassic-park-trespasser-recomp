/* The 64-bit host's side of the game text prompts (tutorial_prompts.c): its GDI operations and the TextOutA hook. */
#ifndef JPT_LINUX_PROMPTS_H
#define JPT_LINUX_PROMPTS_H

void lx_prompts_install(void);
void lx_prompts_reset(void);
unsigned lx_prompts_glyphs_drawn(void);

#endif
