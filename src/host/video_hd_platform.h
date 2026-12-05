/* What video_hd.c needs from the 64-bit host: its GPU presentation of the window and the clock. The Windows x86 host's
 * presentation (a surface window of its own) is in video_hd.c. */
#ifndef JPT_VIDEO_HD_PLATFORM_H
#define JPT_VIDEO_HD_PLATFORM_H

#include <stdint.h>

#include "guest_abi.h"
#include "guest_features.h"
#include "guest_va.h"
#include "video_layout.h"

/* One decoded frame as the game's screen holds it. */
typedef struct vh_frame {
    const uint8_t* rows; /* the first row of picture */
    long stride;         /* bytes from one row of picture to the next */
    int width, shown;    /* the picture's size on the game's screen */
    vl_policy_t policy;
    int rgb565;                  /* else XRGB1555 */
    const uint32_t* palette_map; /* vl_palette_map_t.map, or NULL */
    int palette_changed;
    int stray_line; /* the session found a stray last row */
} vh_frame_t;

/* The game draws through the GPU renderer: HD video can be shown. */
int vh_host_hardware(void);
double vh_host_now_ms(void);
/* The frame over the whole window with its subtitles at the window's size, f NULL for black; layout and the output size
 * are what was shown. 0 with why on a failure. */
int vh_host_show(const vh_frame_t* f, vl_layout_t* layout, int* out_w, int* out_h, const char** why);

/* The 64-bit host follows the video subtitles from the decoder it opens (linux_smack.c). */
static inline void video_subtitles_begin(const char* guest_name) { (void)guest_name; }
static inline void video_subtitles_end(void) {}

/* What the host calls. */
void video_hd_install(void);
int video_hd_playing(void);
/* A present of the game's screen (bits, pitch in bytes, screen_w x screen_h) inside CVideoWnd::Play: 1 when the HD picture was
 * shown in its place. */
int video_hd_present_frame(const uint8_t* bits, long pitch, int screen_w, int screen_h, int rgb565);
/* After the game's own picture was presented. */
void video_hd_main_presented(void);
/* 64-bit host: 1 when a present of the game's own picture must stay off the screen the HD picture owns. */
int video_hd_hold_present(void);
void video_hd_release(void);
int video_hd_picture(int32_t* frame, int* x, int* y, int* w, int* h);

#endif
