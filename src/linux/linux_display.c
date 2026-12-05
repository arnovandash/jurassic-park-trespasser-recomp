#include "linux_display.h"

#include <string.h>
#include <strings.h>

#include "jpt_monitors.h"
#include "linux_d3d.h"
#include "linux_log.h"
#include "linux_window.h"

static struct {
    int configured, monitor;
    jpt_size_t hardware, software;
} S;

int lx_display_monitor_size(int setting, int* width, int* height) {
    lx_window_backend_t* b = lx_window_backend();
    jpt_monitor_t m;
    if (b && b->monitor_size) return b->monitor_size(b, setting, width, height);
    if (!jpt_find_monitor(setting, &m)) return 0;
    *width = m.bounds.right - m.bounds.left;
    *height = m.bounds.bottom - m.bounds.top;
    return *width > 0 && *height > 0;
}

jpt_size_t lx_display_box(const jpt_config_t* cfg, int window_w, int window_h) {
    int monitor_w = window_w, monitor_h = window_h;
    if (cfg->render_preset == JPT_RENDER_NATIVE) lx_display_monitor_size(cfg->monitor, &monitor_w, &monitor_h);
    return jpt_display_box(cfg->render_preset, cfg->render_w, cfg->render_h, cfg->aspect, monitor_w, monitor_h);
}

void lx_display_configure(const jpt_config_t* cfg, int wide) {
    const jpt_size_t box = lx_display_box(cfg, 0, 0);
    jpt_display_plan_t plan;
    S.configured = 1;
    S.monitor = cfg->monitor;
    plan = jpt_display_plan(box, cfg->aspect, 1);
    if (!wide) plan.gameplay = plan.software = jpt_gameplay_mode(box, 0, 0);
    S.hardware = plan.gameplay;
    S.software = plan.software;
    lx_log("display", "gameplay screen %dx%d with Direct3D (render box %dx%d), %dx%d with Software, aspect ratio %s%s",
           S.hardware.width, S.hardware.height, box.width, box.height, S.software.width, S.software.height,
           jpt_aspects[wide ? cfg->aspect : JPT_ASPECT_4_3].key, wide ? "" : " (the widescreen hooks are missing)");
}

void lx_display_reset(void) { memset(&S, 0, sizeof S); }

jpt_size_t lx_display_gameplay_mode(void) { return lx_d3d_hardware() ? S.hardware : S.software; }

jpt_size_t lx_display_hardware_mode(void) { return S.hardware; }

int lx_display_registry_value(const char* name, uint32_t* value) {
    int width;
    if (!S.configured || !name) return 0;
    width = !strcasecmp(name, "Width");
    if (!width && strcasecmp(name, "Height")) return 0;
    const jpt_size_t mode = lx_display_gameplay_mode();
    *value = (uint32_t)(width ? mode.width : mode.height);
    return 1;
}

jpt_size_t lx_display_initial_client(jpt_size_t content, unsigned dpi, int frame_w, int frame_h, int work_w, int work_h) {
    return jpt_fit_window(jpt_client_size_for_dpi(content, dpi), frame_w, frame_h, work_w, work_h);
}

static void screen_limit(int* width, int* height) {
    *width = *height = 0;
    if (S.configured) lx_display_monitor_size(S.monitor, width, height);
}

int lx_display_modes(jpt_size_t* out, int cap) {
    int screen_w, screen_h;
    screen_limit(&screen_w, &screen_h);
    return jpt_display_modes(S.hardware, S.software, screen_w, screen_h, out, cap);
}

int lx_display_mode_listed(int width, int height) {
    int screen_w, screen_h;
    screen_limit(&screen_w, &screen_h);
    return jpt_display_mode_listed(S.hardware, S.software, screen_w, screen_h, width, height);
}
