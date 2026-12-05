/* The HD front end and the HD loading screen on Linux. The painter, layouts and bridges are the Windows host's (frontend_hd.c,
 * loading_hd.c); this is their presenting side: the layer they paint is composed at the host window's resolution over the guest's
 * scaled picture, inside the rectangle the guest screen occupies, before the host's overlays. The guest's own framebuffer is never
 * touched, so a menu the front end cannot show is the game's own picture. */
#ifndef JPT_LINUX_FRONTEND_H
#define JPT_LINUX_FRONTEND_H

#include <stdint.h>

#include "linux_window.h"

/* Installs the loading screen's overrides. */
void lx_frontend_install(void);
void lx_frontend_reset(void);
/* The front end shows HD menus and loading screens at all (a launcher setting on Windows, on here). */
void lx_frontend_enable(int enabled);
int lx_frontend_enabled(void);

/* The UI canvas of the frame being presented (RGB565, TSYNC_UNWRITTEN transparent, pitch in pixels) over a guest screen of
 * guest_w x guest_h; NULL once it is. */
void lx_frontend_set_ui_layer(const uint16_t* bits, long pitch, int guest_w, int guest_h);
/* Before a frame of the guest's screen is shown in a window of window_w x window_h: the menus the game has open are read and their
 * layer painted. Returns 1 when the frame is composed at the window's resolution: a menu layer, the UI canvas or subtitles. */
int lx_frontend_frame(int guest_w, int guest_h, int window_w, int window_h);
/* The guest's picture in the window's resolution, black bars around it, with the HD layer and its pointer or else the UI canvas,
 * and the video subtitles, on top (XRGB8888, an internal buffer valid until the next call). 0 when there is none of them. */
int lx_frontend_compose(const lx_frame_t* in, lx_frame_t* out, int window_w, int window_h, int stretch);
/* The frame is shown: the layer and pointer are cleared until the next frame sets them. */
void lx_frontend_frame_done(void);
/* The HD layer a Direct3D scene shows over itself (the loading screen; the 32-bit renderers' set_frontend), with what changed
 * in it since the last call; NULL when there is none. */
const uint32_t* lx_frontend_scene_layer(int* w, int* h, int dirty[4]);
/* A level load ended or the game's UI loop began a frame. */
void lx_frontend_ui_frame(void);

/* The game's file calls the front end follows: a save was created, a file deleted (their HD picture goes with them). */
void lx_frontend_file_created(const char* guest_path);
void lx_frontend_file_deleted(const char* guest_path);

/* What the last frame showed. */
typedef struct {
    unsigned frames_with_layer, canvas_frames, composed_frames;
    int layer_w, layer_h, view_x, view_y, view_w, view_h;
    int pointer_drawn;
} lx_frontend_stats_t;
void lx_frontend_stats(lx_frontend_stats_t* out);

#endif
