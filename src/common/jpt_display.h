/* Display and render-size arithmetic shared by the host, the launcher and the tests. No Windows calls. */
#ifndef JPT_DISPLAY_H
#define JPT_DISPLAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char* key;   /* aspect_ratio in trespasser.ini */
    const char* label; /* launcher text */
    int num, den;
    int compat_w, compat_h; /* gameplay mode of the software renderer and of the Original preset */
} jpt_aspect_t;

/* The game's scanline rasteriser stores one pixel left of the first row when a left edge rounds just below x = 0; on
 * the original hardware that landed in neighbouring video memory. Drawable surfaces own this much on each side. */
#define JPT_SURFACE_MARGIN 4096u

#define JPT_ASPECT_COUNT 5
extern const jpt_aspect_t jpt_aspects[JPT_ASPECT_COUNT];
/* Index of the key; 0 (4:3) when unknown. */
int jpt_aspect_index(const char* key);

typedef struct {
    const char* key;
    const char* label;
    int width, height;   /* the 16:9 size the preset names; 0 for original and native */
    int ultrawide_width; /* the 21:9 monitor size of that height (2560x1080, 3440x1440, 5120x2160) */
} jpt_render_preset_t;

enum { JPT_ASPECT_4_3 = 0, JPT_ASPECT_16_9 = 1, JPT_ASPECT_21_9 = 3 };

enum { JPT_RENDER_ORIGINAL = 0, JPT_RENDER_NATIVE = 5 };
#define JPT_RENDER_PRESET_COUNT 6
extern const jpt_render_preset_t jpt_render_presets[JPT_RENDER_PRESET_COUNT];
/* Index of the key; -1 when unknown. */
int jpt_render_preset_index(const char* key);

typedef struct {
    int width, height;
} jpt_size_t;

typedef struct {
    int left, top, right, bottom;
} jpt_rect_t;

/* The render box of a preset for an aspect ratio: wider shapes keep the preset's height (21:9 takes the ultrawide
 * monitor sizes), narrower ones its width. Native fits the monitor. {0,0} for Original (the compatibility size). */
jpt_size_t jpt_render_box(int preset, int aspect, int monitor_w, int monitor_h);

/* The render target for a guest surface: the box itself when their shapes differ by less than 2% (the picture is
 * shown in the guest's shape, so that difference never reaches the screen), else the largest size of the guest's
 * shape inside the box. Even sizes. */
jpt_size_t jpt_render_target(jpt_size_t box, int guest_w, int guest_h);

/* The game's own gameplay screen. Direct3D with a render box plays at the box itself, up to JPT_GAMEPLAY_MAX_PIXELS
 * (larger boxes get the largest mode of their shape within it, a multiple of 8 wide and high); the software renderer
 * and Original keep the aspect ratio's compatibility mode. */
#define JPT_GAMEPLAY_MAX_PIXELS (3840 * 2160)
jpt_size_t jpt_gameplay_mode(jpt_size_t box, int aspect, int hardware);

/* What the title bar names: the selected render size with Direct3D, else the gameplay mode. Menus and videos never
 * change it. */
jpt_size_t jpt_title_size(jpt_size_t box, jpt_size_t gameplay, int hardware);

/* Host memory one gameplay mode needs: front and back RGB565 buffers, a 32-bit z-buffer, and the D3D11 renderer's
 * RGB565 reference and 32-bit overlay copies. */
unsigned long long jpt_gameplay_host_bytes(jpt_size_t mode);

/* The game sizes its gameplay text for screens up to 600 lines (32 px at 800x600); taller screens keep that share of
 * the height. */
int jpt_ui_text_height(int game_height, int screen_h);

#define JPT_UI_CANVAS_W 640
#define JPT_UI_CANVAS_H 480

/* The game's 640x480 UI canvas inside a frame: the largest 4:3 rectangle, centred, scale not rounded. */
typedef struct {
    jpt_rect_t rect;
    double scale;
} jpt_ui_canvas_t;

jpt_ui_canvas_t jpt_ui_canvas(int frame_w, int frame_h);
/* The canvas pixel under the centre of a frame pixel, clamped to the canvas; 0 when the frame pixel is outside the
 * canvas rectangle. */
int jpt_ui_to_canvas(const jpt_ui_canvas_t* canvas, int x, int y, int* canvas_x, int* canvas_y);
/* The frame pixel under the centre of a canvas pixel. */
void jpt_ui_to_frame(const jpt_ui_canvas_t* canvas, int canvas_x, int canvas_y, int* x, int* y);
/* The frame rectangle covering a canvas rectangle: left/top rounded down, right/bottom up, so clips never cut a pixel. */
jpt_rect_t jpt_ui_rect_to_frame(const jpt_ui_canvas_t* canvas, jpt_rect_t r);

/* The canvas rectangle of a frame as normalised device coordinates {left, top, right, bottom}. */
void jpt_ui_canvas_ndc(const jpt_ui_canvas_t* canvas, int frame_w, int frame_h, float out[4]);

/* Horizontal view scale of a Hor+ view over the original 4:3 one (vertical field of view kept). */
double jpt_hor_plus_scale(int guest_w, int guest_h);

/* Where content of content_w x content_h is shown in a client area: letterboxed (centred, shape kept) or stretched. */
jpt_rect_t jpt_present_rect(int client_w, int client_h, int content_w, int content_h, int stretch);

/* How the game's screen is shown in the host window. The host client size belongs to the user and the platform and
 * takes effect at once; a change of the game's screen size only changes the view, and only when the first frame of the
 * new screen (the one carrying its generation) is about to be shown: until then the active screen keeps describing the
 * picture on display. */
typedef struct {
    jpt_size_t host;
    jpt_size_t guest;
    unsigned generation;
    int stretch;
    jpt_rect_t view;
    int has_pending;
    jpt_size_t pending_guest;
    unsigned pending_generation;
} jpt_presentation_t;

void jpt_presentation_init(jpt_presentation_t* p, int stretch);
/* Both return 1 when the view changed; a size that is not positive is ignored. */
int jpt_presentation_set_host(jpt_presentation_t* p, int client_w, int client_h);
int jpt_presentation_set_guest(jpt_presentation_t* p, int guest_w, int guest_h);
/* The game asks for a screen of its own. With nothing shown yet it is active at once (returns 1); the size already
 * active cancels a pending request; any other size becomes pending under this generation, replacing an earlier one. */
int jpt_presentation_request_guest(jpt_presentation_t* p, int guest_w, int guest_h, unsigned generation);
/* A frame of this generation is about to be shown: the pending screen becomes active. Returns 1 when it did. Frames of
 * any other generation change nothing. */
int jpt_presentation_commit(jpt_presentation_t* p, unsigned generation);
/* The client size a window that follows the game's shape (Window size Auto, Letterbox) takes for a screen: the width
 * kept, the height of the screen's shape, reduced to fit the work area with its frame. Unchanged for a size that is not
 * positive. */
jpt_size_t jpt_auto_client(jpt_size_t client, jpt_size_t guest, int frame_w, int frame_h, int work_w, int work_h);

typedef struct {
    int committed; /* the pending screen became active */
    int resize;    /* the host client became `client`: the window must be resized to it */
    jpt_size_t client;
} jpt_commit_t;

/* jpt_presentation_commit, and with follow_guest the host client takes the new screen's shape in the same step, so the
 * view, the mouse transform and the window geometry change together. */
jpt_commit_t jpt_presentation_commit_frame(jpt_presentation_t* p, unsigned generation, int follow_guest, int frame_w,
                                           int frame_h, int work_w, int work_h);
/* The view the next committed screen will have in the current host, the active one when nothing is pending. */
jpt_rect_t jpt_presentation_next_view(const jpt_presentation_t* p);
/* The active screen's pixel under a host client pixel (rounded down); 0 when it is outside the view or nothing is
 * shown. */
int jpt_presentation_to_guest(const jpt_presentation_t* p, int client_x, int client_y, int* guest_x, int* guest_y);

/* 1 when a button press at a host client pixel is over the game's 640x480 UI canvas of the shown screen. Outside it
 * (a letterbox or pillarbox around a menu) the press is dropped like one on a black bar; it must not be clamped onto a
 * menu control at the canvas edge. */
int jpt_ui_canvas_accepts_press(const jpt_presentation_t* p, int client_x, int client_y);

/* The client size of a window whose content is content_w x content_h at a monitor's DPI, in physical pixels (96 is
 * 100%). The process is per-monitor DPI aware, so nothing else is scaled. */
jpt_size_t jpt_client_size_for_dpi(jpt_size_t content, unsigned dpi);

/* 1 when a 16-bit raster read from the guest (bpp, width, height, pitch) can be hashed or scaled without its bounds
 * wrapping: sides and pitch at most most_side pixels. */
int jpt_raster_565_valid(uint32_t width, uint32_t height, uint32_t bpp, uint32_t pitch, uint32_t most_side);

/* A swap chain that could not be created, so a transient failure does not leave the window black for the rest of the
 * run: retried at once when the window, the size or the device generation changed, else after a delay that doubles per
 * attempt, 500 ms to 8 s. */
#define JPT_PRESENT_RETRY_MIN_MS 500u
#define JPT_PRESENT_RETRY_MAX_MS 8000u

typedef struct {
    unsigned long long window; /* the presentation window, as an integer; 0 when no failure is recorded */
    int width, height;
    unsigned generation, attempts;
    unsigned long long last_ms;
} jpt_present_failure_t;

unsigned jpt_present_retry_delay_ms(unsigned attempts);
/* 1 when a target should be created (or tried again) now. */
int jpt_present_retry_due(const jpt_present_failure_t* f, unsigned long long window, int width, int height,
                          unsigned generation, unsigned long long now_ms);
void jpt_present_failed(jpt_present_failure_t* f, unsigned long long window, int width, int height, unsigned generation,
                        unsigned long long now_ms);
void jpt_present_succeeded(jpt_present_failure_t* f);

/* A present held back because it would show a blank frame between two menu frames is only right while the UI frame keeps
 * running between the held presents. After this many held presents and this long with no UI frame in between, the menu
 * is being drawn outside the UI frame, and holding would freeze its picture: the presents are shown until a UI frame, or
 * a present the rule does not hold, starts over. */
#define JPT_PRESENT_HOLD_MAX_PRESENTS 16u
#define JPT_PRESENT_HOLD_MAX_MS 500u

typedef struct {
    unsigned held;
    unsigned long long since_ms;
    int released;     /* the hold was given up and stays off until it starts over */
    int released_now; /* set by the step that gave it up */
} jpt_present_hold_t;

/* 1 when this present stays held. */
int jpt_present_hold_step(jpt_present_hold_t* h, int rule_holds, int in_ui_frame, unsigned long long now_ms);

/* The window size choices of dragons-crown-pro-pc: five heights, each as wide as the aspect ratio makes it. */
#define JPT_WINDOW_HEIGHT_COUNT 5
#define JPT_DEFAULT_WINDOW_W 1920
#define JPT_DEFAULT_WINDOW_H 1080
jpt_size_t jpt_window_size_of(int height, int aspect);
void jpt_window_sizes_for(int aspect, jpt_size_t out[JPT_WINDOW_HEIGHT_COUNT]);

/* A client size that fits the work area with its frame, keeping its shape; unchanged when it already fits. */
jpt_size_t jpt_fit_window(jpt_size_t client, int frame_w, int frame_h, int work_w, int work_h);

/* 0-based index of the 1-based monitor setting among `count` monitors listed primary first; 0 when out of range. */
int jpt_monitor_index(int setting, int count);

/* The sample count used for a request: the largest supported count not above it (bit n of supported = n samples). */
unsigned jpt_msaa_pick(unsigned requested, unsigned supported_mask);

/* "1920x1080" or "1920 x 1080"-style parsing: 1 when both numbers are in 320..16384 x 240..16384. */
int jpt_parse_size(const char* text, int* width, int* height);

/* What the presentation surface (the child window the swap chain is made for) shows. Under DWM a region nobody has
 * painted is white, and once a flip-model swap chain has presented, GDI painting must not touch the surface again, so
 * the host paints it black exactly while no frame of the current swap chain has reached the screen. */
typedef enum {
    JPT_SURFACE_UNINITIALIZED = 0, /* never painted: white under DWM */
    JPT_SURFACE_SYSTEM_DEFAULT,    /* DefWindowProc and a class without a brush */
    JPT_SURFACE_BLACK,             /* painted black by the host */
    JPT_SURFACE_LAST_FRAME,        /* the last frame the swap chain presented, kept by the compositor */
    JPT_SURFACE_NEW_FRAME          /* a frame presented now, every pixel written (cleared or covered) */
} jpt_surface_source_t;

typedef struct {
    int window;    /* the surface exists */
    int target;    /* a swap chain is attached to it */
    int presented; /* that swap chain has presented */
} jpt_surface_t;

void jpt_surface_init(jpt_surface_t* s);
void jpt_surface_window_created(jpt_surface_t* s);
/* A new swap chain on the surface; resizing or recreating one with the old as predecessor keeps what is shown. */
void jpt_surface_target_created(jpt_surface_t* s);
/* The swap chain is gone: the window shows its own pixels again. */
void jpt_surface_target_lost(jpt_surface_t* s);
/* Ignored without a swap chain on the surface (another window's present is not this surface's frame). */
void jpt_surface_frame_presented(jpt_surface_t* s);
/* 1 when erase, paint, resize and target loss must fill the surface black. */
int jpt_surface_paints_black(const jpt_surface_t* s);
/* What reaches the screen when the renderer is asked to show a frame (frame_ready) that a hold may keep back. */
jpt_surface_source_t jpt_surface_shown(const jpt_surface_t* s, int frame_ready, int frame_held);
/* BLACK and presented frames only. */
int jpt_surface_source_allowed(jpt_surface_source_t source);

/* The render box a configuration names: the preset's, a custom size (preset < 0), or the monitor's for Native. */
jpt_size_t jpt_display_box(int preset, int custom_w, int custom_h, int aspect, int monitor_w, int monitor_h);

/* What a configuration draws with. gameplay is the size of the guest's own screen: the render box itself when
 * native_gameplay is set (the Windows x86 Direct3D 11 path), else the aspect ratio's compatibility mode. target is the
 * 3D render target for that screen; it is the box whenever the two share a shape, so the picture is never stretched. */
typedef struct {
    jpt_size_t box, gameplay, software, target;
} jpt_display_plan_t;
jpt_display_plan_t jpt_display_plan(jpt_size_t box, int aspect, int native_gameplay);

/* The display modes the game's mode table and options list can hold: its options list has 20 entries, unchecked. */
#define JPT_DISPLAY_MODE_LIMIT 20
/* The sizes DirectDraw lists: the base sizes that fit the screen (0 = no limit) and are not a gameplay mode, then the
 * gameplay modes (hardware first, the software one only when it differs). Returns the count. */
int jpt_display_modes(jpt_size_t hardware, jpt_size_t software, int screen_w, int screen_h, jpt_size_t* out, int cap);
/* 1 when SetDisplayMode accepts the size. */
int jpt_display_mode_listed(jpt_size_t hardware, jpt_size_t software, int screen_w, int screen_h, int width, int height);

#ifdef __cplusplus
}
#endif

#endif
