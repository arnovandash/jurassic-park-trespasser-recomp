#ifndef JPT_LINUX_VULKAN_H
#define JPT_LINUX_VULKAN_H

#include <stddef.h>
#include <stdint.h>

#include "jpt_config.h"
#include "jpt_renderer.h"
#include "linux_d3d.h"
#include "linux_window.h"
#include "video_layout.h"

struct SDL_Window;
struct vh_frame;
struct lx_vsub_image;

#ifdef __cplusplus
extern "C" {
#endif

void lx_vk_configure(const jpt_config_t* cfg, const char* cache_dir);
void lx_vk_set_cli_overrides(const char* renderer_opt, const char* gpu_opt);
void lx_vk_set_env_renderer(const char* renderer_env);
int lx_vk_active(void);
/* The active GPU presenter draws with Vulkan (the window needs SDL_WINDOW_VULKAN); 0 for Direct3D 11 or none. */
int lx_vk_uses_vulkan(void);
const jpt_renderer_decision_t* lx_vk_decision(void);
/* The graphics card the renderer runs on; "the processor" with the Software renderer. */
void lx_vk_card_name(char* out, size_t cap);
/* Why the game runs with the Software renderer although the settings asked for another (or auto found no usable GPU): one
 * line for the player, "" when nothing fell back. The saved setting is never changed. */
const char* lx_vk_graphics_notice(void);

int lx_vk_attach_window(struct SDL_Window* window, uint32_t width, uint32_t height, int fullscreen);
void lx_vk_on_resize(uint32_t width, uint32_t height);
void lx_vk_set_fullscreen(int fullscreen);
void lx_vk_present_frame(const lx_frame_t* frame);
/* The window's pixels a video frame is laid out on; 0 without a GPU presentation. */
int lx_vk_video_output(int* width, int* height);
/* A frame of video_hd.c (f NULL: black) laid out over the whole window, with its subtitle (NULL: none). */
int lx_vk_present_video(const struct vh_frame* f, const vl_layout_t* layout, const struct lx_vsub_image* subtitle);
/* Where a picture of w x h is shown in the window, in pixels (lx_window_backend_t.view). */
lx_view_t lx_vk_view(int w, int h, int scene);
/* The guest's DirectDraw gamma ramp (256 red, green and blue entries), applied by the GPU renderer to what it presents. */
void lx_vk_set_gamma_ramp(const uint16_t* ramp);
void lx_vk_shutdown(void);
/* The Vulkan renderer without a window or presentation, for headless tests; NULL when no device can be created.
 * lx_vk_shutdown closes it. */
const lx_gpu_ops_t* lx_vk_offscreen_gpu(uint32_t width, uint32_t height);

/* The scene the guest's Direct3D device drew this frame (linux_d3d.h), with the host's overlays. */
void lx_vk_present_scene(const lx_scene_frame_t* frame);
/* The window cannot use the GPU renderer (Vulkan, or Direct3D 11 on Windows): this run goes on with the Software renderer. */
void lx_vk_window_failed(const char* why);

#ifdef __cplusplus
}
#endif

#endif
