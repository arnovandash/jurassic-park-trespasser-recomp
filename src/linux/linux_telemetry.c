#include "linux_telemetry.h"

#include <stdio.h>
#include <string.h>

#include "jpt_config.h"
#include "jpt_frame_pacer.h"
#include "jpt_renderer.h"
#include "jpt_worker_pool.h"
#include "linux_d3d.h"
#include "linux_log.h"
#include "linux_memory.h"
#include "linux_processor.h"
#include "linux_settings.h"
#include "linux_vulkan.h"

#define RESULT_MS 300000.0
#define GAME_THREAD_BUSY 0.9
#define CARD_BUSY 0.85

static struct {
    int started, width, height;
    double next_result_ms;
    /* Kept from the first frame: the summary at exit comes after the renderer closed. */
    char card[160];
    uint64_t video_memory;
} S;

static int card_ms(const fm_summary_t* s, double* ms) {
    *ms = s->gpu_samples ? s->gpu_ms : s->gpu_elapsed_ms;
    return s->gpu_samples || s->gpu_elapsed_samples;
}

lx_limit_t lx_telemetry_limit(const fm_summary_t* s, int paced) {
    double card;
    const int measured = card_ms(s, &card), card_busy = measured && card >= CARD_BUSY * s->avg_ms;
    if (s->cpu_ms >= GAME_THREAD_BUSY * s->avg_ms) return LX_LIMIT_PROCESSOR;
    if (paced && !card_busy) return LX_LIMIT_PACING;
    /* A game thread waiting for a render thread that is itself busy is still the processor. */
    if (s->threaded_frames && !card_busy && s->timer_ms[FM_T_RENDER_EXEC] - s->present_ms >= GAME_THREAD_BUSY * s->avg_ms)
        return LX_LIMIT_PROCESSOR;
    return LX_LIMIT_CARD;
}

void lx_telemetry_format_machine(const lx_machine_t* m, char* out, size_t cap) {
    char video[48] = "", ram[32] = "unknown", aa[16] = "off";
    if (!cap) return;
    if (m->video_memory) snprintf(video, sizeof video, " (%.1f GB of video memory for the game)", (double)m->video_memory / 1073741824.0);
    if (m->ram_total) snprintf(ram, sizeof ram, "%.1f GB", (double)m->ram_total / 1073741824.0);
    if (m->msaa > 1) snprintf(aa, sizeof aa, "%ux", m->msaa);
    snprintf(out, cap, "system: %s on %s%s | processor %s, %u threads | RAM %s | picture %dx%d, MSAA %s, Ambient Occlusion %s, "
             "World Detail %s, VSync %s, FPS limit %s", m->renderer, m->card, video, m->processor, m->threads, ram, m->width, m->height,
             aa, m->ambient_occlusion, m->world_detail, m->vsync ? "on" : "off", m->fps_limit);
}

int lx_telemetry_format_result(const fm_summary_t* s, const fm_pacing_t* p, int paced, char* out, size_t cap) {
    static const char* const limits[] = { "limited by the processor", "limited by the graphics card", "held by VSync or the FPS limit" };
    char card[48] = "not measured";
    double ms;
    if (!cap) return 0;
    out[0] = 0;
    if (!s->frames) return 0;
    if (card_ms(s, &ms)) snprintf(card, sizeof card, "%s%.2f ms", s->gpu_samples ? "" : "at most ", ms);
    snprintf(out, cap, "result: %.0f s of gameplay, %.1f FPS on average, 1%% low %.1f FPS, slowest frame %.0f ms, %.1f%% of the frames "
             "under 60 FPS, %.1f%% with memory low | %s: game thread %.2f ms of a %.2f ms frame, graphics card %s", s->seconds, s->fps,
             s->low1_fps, s->max_ms, p->frames ? 100.0 * (double)p->over[0] / (double)p->frames : 0.0,
             p->frames ? 100.0 * (double)p->memory_low_frames / (double)p->frames : 0.0, limits[lx_telemetry_limit(s, paced)], s->cpu_ms,
             s->avg_ms, card);
    return 1;
}

static void log_machine(void) {
    const jpt_config_t* c = lx_settings_current();
    const lx_gpu_ops_t* gpu = lx_d3d_gpu();
    char processor[64], line[640];
    lx_memory_t memory;
    lx_machine_t m;
    uint32_t w = 0, h = 0;
    memset(&m, 0, sizeof m);
    lx_processor_name(processor, sizeof processor);
    if (!S.card[0]) lx_vk_card_name(S.card, sizeof S.card);
    (void)lx_memory_read(&memory, gpu ? gpu->memory : NULL);
    if (memory.gpu_budget) S.video_memory = memory.gpu_budget;
    if (gpu && gpu->target_size) gpu->target_size(&w, &h);
    m.renderer = jpt_renderer_label(lx_vk_decision()->chosen);
    m.card = S.card;
    m.processor = processor;
    m.threads = jpt_wp_logical_processors();
    m.ram_total = memory.ram_total;
    m.video_memory = S.video_memory;
    m.width = w && h ? (int)w : S.width;
    m.height = w && h ? (int)h : S.height;
    m.msaa = gpu ? c->msaa : 1u;
    m.ambient_occlusion = jpt_ao_names[gpu ? c->ambient_occlusion : JPT_AO_OFF];
    m.world_detail = jpt_world_detail_keys[c->world_detail];
    m.vsync = c->vsync;
    m.fps_limit = jpt_fps_limit_keys[c->fps_limit];
    lx_telemetry_format_machine(&m, line, sizeof line);
    lx_log("performance", "%s", line);
}

static void log_result(void) {
    const jpt_config_t* c = lx_settings_current();
    fm_summary_t s;
    fm_pacing_t p;
    char line[512];
    fm_summary(FM_SCOPE_GAMEPLAY, &s);
    fm_pacing(&p);
    if (lx_telemetry_format_result(&s, &p, c->vsync || c->fps_limit != JPT_FPS_LIMIT_UNLIMITED, line, sizeof line))
        lx_log("performance", "%s", line);
}

void lx_telemetry_frame(double now_ms, int width, int height) {
    S.width = width;
    S.height = height;
    if (!S.started) {
        S.started = 1;
        S.next_result_ms = now_ms + RESULT_MS;
        log_machine();
    } else if (now_ms >= S.next_result_ms) {
        S.next_result_ms = now_ms + RESULT_MS;
        log_result();
    }
}

void lx_telemetry_log_summary(void) {
    if (!S.started) return;
    log_machine();
    log_result();
}

void lx_telemetry_reset(void) { memset(&S, 0, sizeof S); }
