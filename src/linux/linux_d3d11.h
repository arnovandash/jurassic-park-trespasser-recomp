/* Direct3D 11 for the 64-bit Windows host: the x86 host's renderer (src/host/ddraw/d3d11_renderer.c, d3d11_seam.h) behind the
 * GPU operations of linux_d3d.h and the presentation of linux_vulkan.h. Built only on Windows. */
#ifndef JPT_LINUX_D3D11_H
#define JPT_LINUX_D3D11_H

#include <stddef.h>
#include <stdint.h>

#include "jpt_config.h"
#include "jpt_perf_policy.h"
#include "linux_d3d.h"
#include "linux_window.h"
#include "video_layout.h"

struct SDL_Window;

#ifdef __cplusplus
extern "C" {
#endif

/* The renderer policy chose Direct3D 11 for this run (linux_vulkan.c). */
void lx_d3d11_configure(const jpt_config_t* cfg, const jpt_perf_policy_t* perf, const char* cache_dir);
void lx_d3d11_window_failed(void);
/* Leaves out as it is when the adapter is unknown. */
void lx_d3d11_card_name(char* out, size_t cap);
const lx_gpu_ops_t* lx_d3d11_gpu(void);
/* The same operations without a window or presentation, for headless tests; lx_d3d11_shutdown closes it. */
const lx_gpu_ops_t* lx_d3d11_offscreen_gpu(uint32_t width, uint32_t height, int render_thread);
/* 0 with why filled when the window cannot present with Direct3D 11. */
int lx_d3d11_attach(struct SDL_Window* window, uint32_t width, uint32_t height, char* why, size_t why_cap);
void lx_d3d11_on_resize(uint32_t width, uint32_t height);
void lx_d3d11_window_size(int* width, int* height);
void lx_d3d11_present_frame(const lx_frame_t* frame);
void lx_d3d11_present_scene(const lx_scene_frame_t* frame);
lx_view_t lx_d3d11_view(int w, int h, int scene);
struct vh_frame;
struct lx_vsub_image;
/* A frame of video_hd.c over the whole window (d3d11_seam_present_video). */
int lx_d3d11_present_video(const struct vh_frame* f, const vl_layout_t* layout, const struct lx_vsub_image* subtitle);
void lx_d3d11_set_gamma(const uint16_t* ramp);
void lx_d3d11_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
