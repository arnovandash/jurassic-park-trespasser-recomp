#include "video_hd_platform.h"

#include "jpt_sync.h"
#include "linux_d3d.h"
#include "linux_video_subtitles.h"
#include "linux_vulkan.h"

int vh_host_hardware(void) { return lx_d3d_hardware(); }

double vh_host_now_ms(void) { return (double)jpt_time_ms(); }

int vh_host_show(const vh_frame_t* f, vl_layout_t* layout, int* out_w, int* out_h, const char** why) {
    lx_vsub_image_t subtitle;
    int w = 0, h = 0, has_subtitle;
    if (!lx_vk_video_output(&w, &h)) {
        *why = "the game window has no GPU presentation";
        return 0;
    }
    *layout = vl_layout(w, h, f ? f->width : 640, f ? f->shown : 480);
    *out_w = w, *out_h = h;
    has_subtitle = f && lx_vsub_image(w, h, layout->video.x, layout->video.y, layout->video.w, layout->video.h, &subtitle);
    if (!lx_vk_present_video(f, layout, has_subtitle ? &subtitle : NULL)) {
        *why = lx_vk_uses_vulkan() ? "Vulkan video presentation failed" : "Direct3D 11 video presentation failed";
        return 0;
    }
    return 1;
}
