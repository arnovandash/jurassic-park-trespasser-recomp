/* The gameplay display of the 64-bit host, planned as the Windows x86 host plans it (jpt_display.h): with Direct3D the guest's
 * gameplay screen is the render box itself within the pixel budget, with Software the Aspect Ratio's compatibility mode. */
#ifndef JPT_LINUX_DISPLAY_H
#define JPT_LINUX_DISPLAY_H

#include <stdint.h>

#include "jpt_config.h"
#include "jpt_display.h"

/* The settings a run plays with; wide is 0 when the widescreen hooks could not be installed (the game then plays at 4:3). */
void lx_display_configure(const jpt_config_t* cfg, int wide);
void lx_display_reset(void);
/* The guest's gameplay screen with the renderer in use, and the one Direct3D plays at; {0, 0} before lx_display_configure. */
jpt_size_t lx_display_gameplay_mode(void);
jpt_size_t lx_display_hardware_mode(void);
/* The value the game's registry key answers for Width or Height; 0 when the name is neither or nothing is configured. */
int lx_display_registry_value(const char* name, uint32_t* value);
/* The sizes DirectDraw lists and accepts, within the monitor when it is known. */
int lx_display_modes(jpt_size_t* out, int cap);
int lx_display_mode_listed(int width, int height);
/* The Monitor setting's size in pixels; 0 when no monitor can be read (no video system yet). */
int lx_display_monitor_size(int setting, int* width, int* height);
/* The render box of the settings in a window of window_w x window_h pixels (Native takes the monitor's size). */
jpt_size_t lx_display_box(const jpt_config_t* cfg, int window_w, int window_h);
/* The first window, placed as the x86 host places it: content at the monitor's scale, reduced in its shape to fit the work area. */
jpt_size_t lx_display_initial_client(jpt_size_t content, unsigned dpi, int frame_w, int frame_h, int work_w, int work_h);

#endif
