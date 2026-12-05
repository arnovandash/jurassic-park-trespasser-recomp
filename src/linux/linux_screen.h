/* The guest's screen: the display mode the guest asked for, the one real window the backend opens for its top-level window, and
 * the pictures presented into it. jpt_presentation decides where a frame lands (letterbox, generation commit). */
#ifndef JPT_LINUX_SCREEN_H
#define JPT_LINUX_SCREEN_H

#include <stdint.h>

#include "jpt_config.h"
#include "linux_window.h"

typedef struct {
    int width, height, bpp;
} lx_display_mode_t;

void lx_screen_reset(void);
lx_display_mode_t lx_screen_mode(void);
/* DirectDraw SetDisplayMode: the guest's screen changes; the host window keeps the user's size. */
void lx_screen_set_mode(int width, int height, int bpp);

/* The host window of the guest's top-level window: opened once, on first use. */
int lx_screen_window_open(const char* title, int client_w, int client_h);
int lx_screen_window_is_open(void);
void lx_screen_window_close(void);
void lx_screen_set_visible(int visible);
void lx_screen_window_client(int* w, int* h);
/* The guest resized its window (SetWindowPos, MoveWindow): the host window stays as the player has it. */
void lx_screen_guest_resized(int w, int h);
/* The window the settings ask for: size, monitor and display mode (the SDL3 backend; other backends take the guest's size). */
void lx_screen_window_request(const jpt_config_t* settings, lx_window_desc_t* d);

/* Shows a frame of the guest's screen. */
void lx_screen_present(const lx_frame_t* frame);
/* The same for a frame whose picture is the GPU's scene. */
void lx_screen_present_scene(int width, int height);
/* The UI canvas is up: in its menus, pointer positions are the canvas's (ui_canvas.c). */
void lx_screen_set_ui_canvas(int on);
int lx_screen_canvas_active(void);
/* 0 for a press the canvas cannot take: outside it. */
int lx_screen_press_accepted(int cx, int cy);
/* A client pixel in the frame the host's overlays were last drawn on (the window, or the guest screen). */
void lx_screen_client_to_overlay(int cx, int cy, int* ox, int* oy);
/* A guest pixel of the last frame in the host's overlay layer (the virtual cursor's). */
void lx_screen_guest_to_overlay(int gx, int gy, int* ox, int* oy);
/* While held() says so, the guest's DirectDraw presents are not shown (ui_canvas_present_held); NULL: never. */
void lx_screen_set_present_hold(int (*held)(void));
int lx_screen_present_held(void);
/* Asked for every present of the game's picture, scene or frame (loading_hd_present_held); NULL: never. */
void lx_screen_set_load_hold(int (*held)(void));
unsigned lx_screen_frames(void);
/* Headless runs: ends the run (LX_STOP) after this many frames were presented; 0 = never. */
void lx_screen_set_frame_limit(unsigned frames);
/* Called after each presented frame with its number; lets a headless run feed input at a known frame. */
typedef void (*lx_frame_hook_fn)(unsigned frame, void* user);
void lx_screen_set_frame_hook(lx_frame_hook_fn fn, void* user);
/* A host client pixel as a guest screen pixel; 0 when it falls outside the picture. */
int lx_screen_client_to_guest(int cx, int cy, int* gx, int* gy);

#endif
