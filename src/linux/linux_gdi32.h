/* The gdi32 functions the guest calls. Device contexts, bitmaps, brushes, pens, fonts and regions are guest objects behind 32-bit
 * tokens (a slot and a generation, so a stale token fails); DIB sections live in guest memory. A window's device context
 * draws into that window's client surface, which is presented through linux_screen.h. */
#ifndef JPT_LINUX_GDI32_H
#define JPT_LINUX_GDI32_H

#include <stddef.h>
#include <stdint.h>

#include "linux_hle.h"

const hle_entry_t* hle_gdi32_table(size_t* count);
void hle_gdi32_init(void);
void hle_gdi32_shutdown(void);

/* GetDC / BeginPaint for a window, and the matching release. 0 when the window has no client area. */
/* Frees a GDI object of the guest by its handle (a host that replaced it). */
void lx_gdi_delete_object(uint32_t handle);
/* The host's prompts (tutorial_prompts.c): hook() sees each TextOutA first and returns 1 when it drew the line itself. */
void lx_gdi_set_text_hook(int (*hook)(uint32_t hdc, int x, int y, uint32_t text, int count));
/* While drawing() answers 1, TextOutA's text is also kept in the text layer (text_layer.h). */
void lx_gdi_set_text_layer(int (*drawing)(void));
/* The text hook is about to draw into this device box of hdc (tutorial prompts' tp_text_box). */
void lx_gdi_text_box(uint32_t hdc, int x0, int y0, int x1, int y1);
/* sink() hears of every GDI write before it is made: the surface's top row and the box it can change (NULL: anywhere). */
void lx_gdi_set_draw_sink(void (*sink)(const uint8_t* bits, const int32_t* box));
/* An aliased copy of a guest font at an lfHeight; a bold stand-in when the token is stale. */
uint32_t lx_gdi_font_resized(uint32_t font, int height);
int lx_gdi_text_width(uint32_t font, const char* s, int count);
/* The font token that was selected, 0 when either token is stale. */
uint32_t lx_gdi_select_font(uint32_t hdc, uint32_t font);
uint32_t lx_gdi_text_color(uint32_t hdc);
void lx_gdi_set_text_color(uint32_t hdc, uint32_t colorref);
/* TextOutA without the hooks. */
int lx_gdi_text_out(uint32_t hdc, int x, int y, const char* s, int count);
/* Writes the pixels of a host XRGB image that differ from key. */
int lx_gdi_blit_keyed(uint32_t hdc, int x, int y, const uint32_t* pixels, int width, int height, uint32_t key);
/* While active() says so, TextOutA draws LOC's lines (white, shadowed, transparent, at loc_font_px size). */
void lx_gdi_set_text_boost(int (*active)(void));
uint32_t lx_gdi_window_dc(uint32_t hwnd, int client_w, int client_h);
/* GetDC(NULL): the screen's context, for measuring text and reading device caps; it has no surface, so drawing on it fails. */
uint32_t lx_gdi_screen_dc(void);
/* The advance of one character in a font the guest created; 0 for a stale token. */
int lx_gdi_font_char_width(uint32_t font, unsigned char c);
/* A non-antialiased copy of a guest font; 0 for a stale token. */
uint32_t lx_gdi_font_aliased(uint32_t font);
int lx_gdi_font_extent(uint32_t font, unsigned char c, int* width, int* height);
int lx_gdi_release_dc(uint32_t hdc);
/* The window no longer exists: its surface and the contexts on it go. */
void lx_gdi_window_gone(uint32_t hwnd);
/* A device context over a DirectDraw surface's pixels (guest memory, top row first); drawing writes them in place. */
uint32_t lx_gdi_surface_dc(uint32_t guest_bits, int width, int height, int pitch, int bpp, uint32_t green_mask);
int lx_gdi_release_surface_dc(uint32_t hdc);
/* Fills rect {left, top, right, bottom} of a device context with a brush token (or a COLOR_xxx + 1 value). */
int lx_gdi_fill_rect(uint32_t hdc, const int32_t* rect, uint32_t brush);
/* DrawTextExA: formats text_va (count -1 = NUL-terminated) in rect {left, top, right, bottom} (updated by DT_CALCRECT) and draws it.
 * margins = {left, right} from a DRAWTEXTPARAMS or NULL. Returns the text height, 0 on failure. */
int lx_gdi_draw_text(uint32_t hdc, uint32_t text_va, int count, int32_t* rect, uint32_t flags, const int32_t* margins);
/* DrawEdge on rect (shrunk by BF_ADJUST); 3D edges of the classic button palette. */
int lx_gdi_draw_edge(uint32_t hdc, int32_t* rect, uint32_t edge, uint32_t flags);
/* Presents the window's client surface. */
void lx_gdi_present_window(uint32_t hwnd);
unsigned lx_gdi_object_count(void);
unsigned lx_gdi_blit_count(void);

#endif
