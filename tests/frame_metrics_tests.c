/* Frame pacing statistics and per-frame renderer work (src/host/frame_metrics.c) from synthetic frame sequences: percentiles,
 * 1% and 0.1% lows, CPU and present time, rendered against presented frames, windows, gameplay warm-up and stalls,
 * asynchronous GPU samples, counters, the log and overlay text and the F6 modes. No Windows header beyond the clock: the
 * same source runs on Windows and Linux. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "frame_metrics.h"
#include "perf_sections.h"

static int g_checks, g_failures;

#define CHECK(cond, ...)                                                                                                \
    do {                                                                                                                \
        g_checks++;                                                                                                     \
        if (!(cond)) {                                                                                                  \
            g_failures++;                                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                 \
            printf(__VA_ARGS__);                                                                                        \
            printf("\n");                                                                                               \
        }                                                                                                               \
    } while (0)

static int close_to(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }

static double s_now;

static void start(void) {
    fm_reset();
    s_now = 1000.0;
    fm_frame_presented(s_now, 0);
}

static unsigned frame(double ms, int gameplay) {
    s_now += ms;
    return fm_frame_presented(s_now, gameplay);
}

static void test_uniform_frames(void) {
    fm_summary_t s;
    start();
    for (int i = 0; i < 1000; i++) frame(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.frames == 1000, "1000 intervals after the first frame (%llu)", s.frames);
    CHECK(close_to(s.avg_ms, 16.0, 1e-9) && close_to(s.p50_ms, 16.0, 1e-9) && close_to(s.p999_ms, 16.0, 1e-9), "every statistic of a steady 16 ms run is 16 ms");
    CHECK(close_to(s.fps, 62.5, 1e-9) && close_to(s.low1_fps, 62.5, 1e-9) && close_to(s.low01_fps, 62.5, 1e-9), "62.5 FPS and the lows equal it (%.3f %.3f)", s.low1_fps, s.low01_fps);
    CHECK(close_to(s.seconds, 16.0, 1e-9) && s.min_ms == 16.0 && s.max_ms == 16.0, "16 s, min and max 16 ms");
}

static void test_percentiles_and_lows(void) {
    fm_summary_t s;
    start();
    for (int i = 0; i < 990; i++) frame(10.0, 0);
    for (int i = 0; i < 10; i++) frame(50.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.p50_ms, 10.0, 1e-9) && close_to(s.p95_ms, 10.0, 1e-9) && close_to(s.p99_ms, 10.0, 1e-9), "rank 990 of 1000 is still a 10 ms frame (p99 %.2f)", s.p99_ms);
    CHECK(close_to(s.p999_ms, 50.0, 1e-9) && s.max_ms == 50.0, "p99.9 (rank 999) is a 50 ms frame (%.2f)", s.p999_ms);
    CHECK(close_to(s.low1_fps, 20.0, 1e-9) && close_to(s.low01_fps, 20.0, 1e-9), "the slowest 10 and the slowest 1 are 50 ms: 20 FPS (%.3f %.3f)", s.low1_fps, s.low01_fps);
    CHECK(close_to(s.avg_ms, 10.4, 1e-9), "average 10.4 ms (%.4f)", s.avg_ms);

    start();
    for (int i = 0; i < 999; i++) frame(10.0, 0);
    frame(100.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.low1_fps, 1000.0 / 19.0, 1e-6), "1%% low = mean of the slowest 10 frames (100 + 9 x 10) / 10 = 19 ms (%.4f FPS)", s.low1_fps);
    CHECK(close_to(s.low01_fps, 10.0, 1e-9), "0.1%% low = the single slowest frame, 100 ms (%.4f FPS)", s.low01_fps);

    start();
    for (int i = 0; i < 50; i++) frame(10.0, 0);
    frame(300.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.max_ms == 300.0 && close_to(s.p999_ms, 300.0, 1e-9) && close_to(s.low01_fps, 1000.0 / 300.0, 1e-9), "a 300 ms frame past the histogram is kept exactly (max %.1f, p99.9 %.1f)", s.max_ms, s.p999_ms);
    CHECK(close_to(s.low1_fps, 1000.0 / 300.0, 1e-9), "with 51 frames the slowest 1%% is one frame (%.4f)", s.low1_fps);
}

static void test_cpu_present_and_rendered(void) {
    fm_summary_t s;
    start();
    for (int i = 0; i < 100; i++) {
        fm_frame_rendered();
        fm_frame_rendered();
        fm_note_present(4.0);
        frame(16.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.cpu_ms, 12.0, 1e-9) && close_to(s.present_ms, 4.0, 1e-9), "CPU = interval - present wait (%.3f, %.3f)", s.cpu_ms, s.present_ms);
    CHECK(s.rendered == 200 && close_to(s.rendered_fps, 2.0 * s.fps, 1e-9), "two rendered frames per presented one (%llu)", s.rendered);
    start();
    fm_note_present(50.0);
    frame(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.present_ms, 16.0, 1e-9) && s.cpu_ms == 0.0, "a present wait longer than the interval is clamped to it");
}

static void test_counters_and_timers(void) {
    fm_summary_t s;
    fm_reset();
    fm_count(FM_BATCHES, 1000);
    s_now = 1000.0;
    fm_frame_presented(s_now, 0);
    for (int i = 0; i < 10; i++) {
        fm_count(FM_BATCHES, 3);
        fm_count(FM_UPLOAD_BYTES, 1048576);
        fm_count(FM_READBACK_BYTES, 1000);
        fm_count(FM_READBACK_WANTED_BYTES, 250);
        fm_count(FM_TEXTURE_HITS, 99);
        fm_count(FM_TEXTURE_MISSES, 1);
        fm_count(FM_COUNTERS, 5);
        fm_time(FM_T_UPLOAD, 0.5);
        fm_time(FM_T_SYNC, -1.0);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.per_frame[FM_BATCHES], 3.0, 1e-9), "per-frame counters; work done before the first frame is not counted (%.3f)", s.per_frame[FM_BATCHES]);
    CHECK(close_to(s.per_frame[FM_UPLOAD_BYTES], 1048576.0, 1e-6) && close_to(s.timer_ms[FM_T_UPLOAD], 0.5, 1e-9) && s.timer_ms[FM_T_SYNC] == 0.0,
          "bytes and timers per frame; a negative time is ignored");
    {
        char line[1400];
        fm_format_work(&s, line, sizeof line);
        CHECK(strstr(line, "texture cache 99.0% hits") != NULL, "hit rate in the work line (%s)", line);
        CHECK(strstr(line, "25% inside the asked rectangle") != NULL, "share of readback bytes the CPU asked for");
        CHECK(strstr(line, "pipeline cache n/a") != NULL, "a cache nobody reported is n/a");
        CHECK(strstr(line, "GPU textures created") == NULL, "no renderer creates where no host counted them (%s)", line);
    }
}

/* The 64-bit host counts the guest's surfaces as hits and misses and the renderer's own textures apart. */
static void test_gpu_textures(void) {
    fm_summary_t s;
    char line[1400];
    start();
    for (int i = 0; i < 4; i++) {
        fm_count(FM_TEXTURE_HITS, 3);
        fm_count(FM_TEXTURE_MISSES, 1);
        fm_count(FM_GPU_TEXTURES_CREATED, 2);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    fm_format_work(&s, line, sizeof line);
    CHECK(strstr(line, "texture cache 75.0% hits (1.00 misses per frame); GPU textures created 2.00 per frame") != NULL,
          "guest misses and renderer creates side by side (%s)", line);
}

/* The guest thread's exclusive split (linux_spine.c) only prints where a spine fed it, with what its own clock reads cost. */
static void test_guest_split(void) {
    fm_summary_t s;
    char line[600];
    start();
    frame(10.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(!fm_format_guest(&s, 25.0, line, sizeof line) && !line[0], "no guest line where no spine counted imports");
    start();
    for (int i = 0; i < 4; i++) {
        fm_count(FM_GUEST_IMPORTS, 100);
        fm_count(FM_GUEST_CLOCK_READS, 400);
        fm_time(FM_T_GUEST_LIFTED, 6.0);
        fm_time(FM_T_GUEST_IMPORTS, 2.0);
        fm_time(FM_T_GUEST_RELEASED, 1.0);
        fm_time(FM_T_GUEST_MACHINE, 0.5);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_guest(&s, 25.0, line, sizeof line), "a guest line once imports were counted");
    CHECK(strstr(line, "lifted code 6.00 ms, host imports 2.00 ms (100 calls, 20.00 us each)") != NULL, "lifted and import time per frame (%s)", line);
    CHECK(strstr(line, "machine released 1.00 ms") != NULL && strstr(line, "machine lock wait 0.50 ms") != NULL, "released and lock wait (%s)", line);
    CHECK(strstr(line, "profiling about 0.010 ms (400 clock reads of 25 ns)") != NULL, "the profiler's own cost (%s)", line);
    CHECK(strstr(line, "on a processor") == NULL, "no processor time where none was read (%s)", line);
    start();
    for (int i = 0; i < 4; i++) {
        fm_count(FM_GUEST_IMPORTS, 100);
        fm_time(FM_T_GUEST_LIFTED, 6.0);
        fm_time(FM_T_GUEST_IMPORTS, 2.0);
        fm_time(FM_T_GUEST_ON_CPU, 5.5);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_guest(&s, 25.0, line, sizeof line), "a guest line with processor time");
    CHECK(strstr(line, "on a processor 5.50 ms; lifted code and imports 8.00 ms, so at least 2.50 ms of them preempted or paging") != NULL,
          "the time the thread was not running (%s)", line);
}

static void test_flip_split(void) {
    fm_summary_t s;
    char line[400];
    start();
    frame(10.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(!fm_format_flip(&s, line, sizeof line) && !line[0], "no Flip line where no renderer frame was timed");
    start();
    for (int i = 0; i < 4; i++) {
        fm_time(FM_T_FLIP_TARGET, 1.0);
        fm_time(FM_T_FLIP_FRONTEND, 0.5);
        fm_time(FM_T_FLIP_HOST_LAYER, 0.25);
        fm_time(FM_T_FLIP_PRESENT, 4.0);
        fm_time(FM_T_FLIP_PANEL, 2.0);
        fm_count(FM_TARGET_FILLED_PIXELS, 250000);
        fm_count(FM_TARGET_SCANNED_PIXELS, 3686400);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_flip(&s, line, sizeof line), "a Flip line once its parts were timed");
    CHECK(strstr(line, "target sync 1.00 ms, frontend 0.50 ms, host layer 0.25 ms, renderer frame 4.00 ms (of it the HUD and menus recorded for the GPU 2.00 ms)") != NULL,
          "each part of the Flip per frame (%s)", line);
    CHECK(strstr(line, "target CPU copy: 0.25 Mpx set by captures, 3.69 Mpx compared") != NULL,
          "the target's CPU-copy work per frame (%s)", line);
    start();
    for (int i = 0; i < 2; i++) {
        fm_time(FM_T_FLIP_PRESENT, 4.0);
        fm_count(FM_TARGET_FILLED_PIXELS, 500000);
        fm_count(FM_TARGET_FILL_SKIPPED_PIXELS, 3186400);
        fm_count(FM_TARGET_SCANNED_PIXELS, 3686400);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(fm_format_flip(&s, line, sizeof line) &&
              strstr(line, "0.50 Mpx set by captures (3.19 Mpx already marked), 3.69 Mpx compared") != NULL,
          "captures that found tiles already marked (%s)", line);
}

static void test_unknown_readback_share(void) {
    fm_summary_t s;
    char line[1400];
    start();
    fm_count(FM_READBACKS, 1);
    fm_count(FM_READBACK_BYTES, 4096);
    frame(10.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    fm_format_work(&s, line, sizeof line);
    CHECK(strstr(line, "n/a inside the asked rectangle") != NULL, "a backend that does not report the asked rectangle shows n/a, not 0%% (%s)", line);
}

static void test_windows(void) {
    fm_summary_t s;
    unsigned closed = 0, overlay_closes = 0, frames = 0;
    start();
    while (!(closed & FM_CLOSED_WINDOW)) {
        closed = frame(10.0, 0);
        frames++;
        if (closed & FM_CLOSED_OVERLAY) overlay_closes++;
    }
    CHECK(frames == 500 && overlay_closes == 5, "5 s of 10 ms frames: the log window closes at frame 500, the overlay one 5 times (%u, %u)", frames, overlay_closes);
    fm_summary(FM_SCOPE_OVERLAY, &s);
    CHECK(s.frames == 100 && close_to(s.fps, 100.0, 1e-9), "the overlay shows the last completed second (%llu frames)", s.frames);
    fm_summary(FM_SCOPE_WINDOW, &s);
    CHECK(s.frames == 500, "the log window holds its 5 s (%llu)", s.frames);
    frame(10.0, 0);
    fm_summary(FM_SCOPE_WINDOW, &s);
    CHECK(s.frames == 500, "a window keeps its numbers until the next one completes");
}

static void test_gameplay(void) {
    fm_summary_t s;
    start();
    for (int i = 0; i < 50; i++) frame(30.0, 0);
    for (unsigned i = 0; i < FM_WARMUP_FRAMES; i++) frame(40.0, 1);
    for (int i = 0; i < 100; i++) frame(10.0, 1);
    fm_summary(FM_SCOPE_GAMEPLAY, &s);
    CHECK(s.frames == 100 && close_to(s.avg_ms, 10.0, 1e-9), "menus and the first %u level frames are left out (%llu, %.2f)", FM_WARMUP_FRAMES, s.frames, s.avg_ms);
    frame(2500.0, 1);
    for (int i = 0; i < 10; i++) frame(10.0, 1);
    fm_summary(FM_SCOPE_GAMEPLAY, &s);
    CHECK(s.frames == 100 && s.max_ms == 10.0, "a stall restarts the warm-up and is not a gameplay frame");
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.stalls == 1 && s.max_ms == 2500.0, "the session keeps the stall, counted (%llu)", s.stalls);
}

static void test_gpu_samples(void) {
    fm_summary_t s;
    char line[1400];
    start();
    for (int i = 0; i < 10; i++) frame(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    fm_format_timing(&s, "session", line, sizeof line);
    CHECK(s.gpu_samples == 0 && strstr(line, "GPU execution N/A, GPU elapsed N/A") != NULL, "no timestamp result: N/A, never a made-up number (%s)", line);
    fm_gpu_sample(5.0);
    fm_gpu_sample(7.0);
    fm_gpu_sample(NAN);
    fm_gpu_sample(-1.0);
    frame(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.gpu_samples == 2 && close_to(s.gpu_ms, 6.0, 1e-9) && s.gpu_max_ms == 7.0, "late GPU samples average on their own; invalid ones are dropped");
    CHECK(s.gpu_elapsed_samples == 0, "execution samples are not elapsed samples");
    fm_format_timing(&s, "session", line, sizeof line);
    CHECK(strstr(line, "1% low") && strstr(line, "p99.9") && strstr(line, "GPU execution 6.00 ms") && strstr(line, "GPU elapsed N/A"),
          "a backend that measures only execution shows elapsed as N/A (%s)", line);
    fm_gpu_elapsed_sample(9.0);
    fm_summary(FM_SCOPE_SESSION, &s);
    fm_format_timing(&s, "session", line, sizeof line);
    CHECK(s.gpu_elapsed_samples == 1 && s.gpu_samples == 2 && strstr(line, "GPU elapsed 9.00 ms"), "elapsed timeline kept apart (%s)", line);
}

static void test_sections(void) {
    fm_summary_t s;
    long long five_ms;
#ifdef _WIN32
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    five_ms = f.QuadPart / 200;
#else
    five_ms = 5000000;
#endif
    start();
    perf_section_commit(PS_AI, 0, five_ms);
    perf_section_commit(PS_PHYSICS_HUMAN_IDOF, 0, five_ms);
    perf_section_commit(PS_PHYSICS_ANIMAL_IDOF, 0, five_ms);
    frame(20.0, 0);
    frame(20.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(perf_section_ms(0, five_ms), 5.0, 0.001) && close_to(perf_section_ms(five_ms, 3 * five_ms), 10.0, 0.001),
          "counter stamps convert at the counter's own frequency (%.4f ms for 5)", perf_section_ms(0, five_ms));
    CHECK(close_to(s.timer_ms[FM_T_AI], 2.5, 0.01) && close_to(s.timer_ms[FM_T_PHYSICS], 5.0, 0.02), "guest sections become per-frame AI %.3f and physics %.3f ms (both skeleton steps)", s.timer_ms[FM_T_AI], s.timer_ms[FM_T_PHYSICS]);
}

static void test_raster_sections_are_not_dead(void) {
    fm_summary_t s;
    char line[1800];
    long long ms;
#ifdef _WIN32
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    ms = f.QuadPart / 1000;
#else
    ms = 1000000;
#endif
    start();
    perf_section_commit(PS_CPU_POLYGONS, 0, 8 * ms);
    perf_section_commit(PS_RASTER_LOCK, 0, 2 * ms);
    perf_section_commit(PS_DRAW_RECORD, 0, 3 * ms);
    perf_section_commit(PS_DRAW_REPLAY, 0, 6 * ms);
    fm_count(FM_CPU_POLYGON_PIXELS, 4000);
    fm_count(FM_UPLOADS_NEW, 1), fm_count(FM_UPLOADS_FULL, 2), fm_count(FM_UPLOADS_PARTIAL, 3), fm_count(FM_UPLOADS_DEMOTED, 1);
    frame(20.0, 0);
    frame(20.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.timer_ms[FM_T_CPU_POLYGONS], 4.0, 0.02) && close_to(s.timer_ms[FM_T_RASTER_LOCK], 1.0, 0.01),
          "DrawPolygon %.3f and Lock %.3f ms per frame, from sections committed on the guest thread", s.timer_ms[FM_T_CPU_POLYGONS],
          s.timer_ms[FM_T_RASTER_LOCK]);
    CHECK(close_to(s.timer_ms[FM_T_DRAW_RECORD], 1.5, 0.01) && close_to(s.timer_ms[FM_T_DRAW_REPLAY], 3.0, 0.01),
          "draw record %.3f and replay %.3f ms per frame, from the sections", s.timer_ms[FM_T_DRAW_RECORD], s.timer_ms[FM_T_DRAW_REPLAY]);
    CHECK(close_to(s.per_frame[FM_CPU_POLYGON_PIXELS], 2000.0, 0.5) && close_to(s.per_frame[FM_UPLOADS_PARTIAL], 1.5, 0.01),
          "pixel and upload-cause counters average per frame (%.1f px, %.2f partial)", s.per_frame[FM_CPU_POLYGON_PIXELS],
          s.per_frame[FM_UPLOADS_PARTIAL]);
    fm_format_work(&s, line, sizeof line);
    CHECK(strstr(line, "DrawPolygon (inclusive") && strstr(line, "of it CPU polygon Locks 1.00 ms over 2000 px per frame") &&
              strstr(line, "dirty rectangle 1.50, made dynamic 0.500") &&
              strstr(line, "DrawPrimitive recorded 1.50 ms + replayed 3.00 ms"),
          "the work line reports them: %s", line);
}

static void test_gpu_stages(void) {
    fm_summary_t s;
    char line[600];
    const double one[FM_GPU_STAGES] = { 4.0, 1.0, 0.5, 2.0, 1.5 }, two[FM_GPU_STAGES] = { 6.0, 0.0, 0.5, 0.0, 2.5 };
    start();
    fm_gpu_elapsed_sample(9.0);
    fm_gpu_elapsed_sample(9.5);
    fm_gpu_stage_sample(one);
    fm_gpu_stage_sample(two);
    frame(20.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.gpu_stage_samples == 2 && close_to(s.gpu_stage_ms[FM_GPU_SCENE], 5.0, 0.001) && close_to(s.gpu_stage_ms[FM_GPU_WATER], 0.5, 0.001) &&
              close_to(s.gpu_stage_ms[FM_GPU_AO], 1.0, 0.001) && close_to(s.gpu_stage_ms[FM_GPU_WINDOW], 2.0, 0.001),
          "stage timestamps average per timed frame (scene %.2f, water %.2f, AO %.2f, window %.2f)", s.gpu_stage_ms[FM_GPU_SCENE],
          s.gpu_stage_ms[FM_GPU_WATER], s.gpu_stage_ms[FM_GPU_AO], s.gpu_stage_ms[FM_GPU_WINDOW]);
    CHECK(fm_format_gpu_stages(&s, line, sizeof line) && strstr(line, "scene draws 5.00 ms") && strstr(line, "stages 9.00 ms, whole frame 9.25 ms"),
          "the GPU timeline line names the stages and compares their sum with the whole frame: %s", line);
    start();
    frame(20.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(!fm_format_gpu_stages(&s, line, sizeof line) && !line[0], "no stage line while no frame carried stage timestamps");
    start();
    fm_gpu_stage_sample_sums(40.0, 100.0, 10.0, 20.0, 10.0);
    fm_gpu_stage_sample_sums(1.0, 1.0, 0.0, 0.0, 0.0);
    frame(20.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.gpu_stage_samples == 1 && close_to(s.gpu_stage_ms[FM_GPU_SCENE], 4.0, 0.001) && close_to(s.gpu_stage_ms[FM_GPU_COMPOSE], 7.0, 0.001) &&
              close_to(s.gpu_stage_ms[FM_GPU_AO], 1.0, 0.001) && close_to(s.gpu_stage_ms[FM_GPU_WINDOW], 2.0, 0.001) && s.gpu_stage_ms[FM_GPU_WATER] == 0.0,
          "Vulkan's timestamp sums become per-frame stages (scene %.2f, composition %.2f, AO %.2f, window %.2f)", s.gpu_stage_ms[FM_GPU_SCENE],
          s.gpu_stage_ms[FM_GPU_COMPOSE], s.gpu_stage_ms[FM_GPU_AO], s.gpu_stage_ms[FM_GPU_WINDOW]);
}

static void test_overlay_text_and_modes(void) {
    fm_summary_t s;
    char text[512];
    int lines = 1;
    start();
    for (int i = 0; i < 200; i++) {
        fm_count(FM_DRAW_CALLS, 400);
        frame(10.0, 0);
    }
    fm_summary(FM_SCOPE_OVERLAY, &s);
    fm_format_overlay(&s, text, sizeof text);
    for (const char* p = text; *p; p++) lines += *p == '\n';
    CHECK(!strncmp(text, "FPS 100.0 | 10.00 ms\n", 21), "overlay first line (%s)", text);
    CHECK(lines == 8 && strstr(text, "GPU execution N/A | elapsed N/A ms") && strstr(text, "draws 400"), "eight short lines, unmeasured GPU shown as N/A (%d)", lines);
    CHECK(fm_overlay_next(FM_OVERLAY_OFF) == FM_OVERLAY_FPS && fm_overlay_next(FM_OVERLAY_FPS) == FM_OVERLAY_PERF &&
              fm_overlay_next(FM_OVERLAY_PERF) == FM_OVERLAY_OFF && fm_overlay_next(7) == FM_OVERLAY_OFF,
          "F6 cycles off, FPS, performance, off");
    CHECK(!strcmp(fm_overlay_name(FM_OVERLAY_PERF), "performance") && !strcmp(fm_overlay_name(-1), "off"), "mode names");
    fm_format_overlay(&s, text, 8);
    CHECK(strlen(text) == 7, "a short buffer is truncated, never overrun");
}

static int s_logged;
static char s_last[1400];
static void log_line(const char* line) {
    s_logged++;
    snprintf(s_last, sizeof s_last, "%s", line);
}

static void test_log_summary(void) {
    start();
    fm_log_summary(log_line);
    CHECK(s_logged == 0, "nothing presented: nothing logged");
    for (int i = 0; i < 10; i++) frame(10.0, 0);
    fm_log_summary(log_line);
    CHECK(s_logged == 2 && !strncmp(s_last, "per frame:", 10), "session timing and work lines, no gameplay lines without gameplay (%d)", s_logged);
    for (unsigned i = 0; i < FM_WARMUP_FRAMES + 5; i++) frame(10.0, 1);
    s_logged = 0;
    fm_log_summary(log_line);
    CHECK(s_logged == 5 && !strncmp(s_last, "gameplay pacing:", 16), "gameplay adds its two lines and the pacing line (%d)", s_logged);
    fm_log_summary(NULL);
}

/* Frames over each limit, the slowest sustained second, five and ten seconds of one gameplay run, the slowest frames with
 * what held them, and the frames the gameplay statistics leave out. */
static void test_pacing(void) {
    fm_pacing_t p;
    char line[1600];
    start();
    fm_note_memory(0, 8000.0);
    for (unsigned i = 0; i < FM_WARMUP_FRAMES; i++) frame(10.0, 1);
    for (int i = 0; i < 600; i++) frame(10.0, 1);
    fm_note_memory(1, 500.0);
    fm_time(FM_T_GUEST_LIFTED, 30.0);
    fm_time(FM_T_GUEST_IMPORTS, 5.0);
    fm_time(FM_T_TERRAIN, 1.0);
    fm_count(FM_FILE_READS, 2);
    fm_count(FM_FILE_READ_BYTES, 4096);
    fm_count(FM_GAME_MESH_POLYGONS, 212);
    fm_count(FM_IMPOSTORS_BUILT, 106);
    frame(40.0, 1);
    fm_note_memory(0, 8000.0);
    for (int i = 0; i < 100; i++) frame(20.0, 1);
    frame(1500.0, 1);
    for (unsigned i = 0; i < FM_WARMUP_FRAMES; i++) frame(10.0, 1);
    for (int i = 0; i < 5; i++) frame(60.0, 1);
    fm_pacing(&p);
    CHECK(p.frames == 706 && p.warmup_frames == 2 * FM_WARMUP_FRAMES && p.stall_frames == 1,
          "counted, warm-up and stall frames add up to every gameplay frame (%llu, %llu, %llu)", p.frames, p.warmup_frames, p.stall_frames);
    CHECK(p.over[0] == 106 && p.over[1] == 6 && p.over[2] == 6 && p.over[3] == 6 && p.over[4] == 5 && p.over[5] == 0,
          "frames over 16.67/20/25/33.33/50/100 ms (%llu %llu %llu %llu %llu %llu)", p.over[0], p.over[1], p.over[2], p.over[3], p.over[4], p.over[5]);
    CHECK(close_to(p.worst_ms[0], 1000.0 / 49.0, 1e-9) && close_to(p.worst_end_s[0], 8.2, 1e-9),
          "slowest second: the 40 ms frame and nine 20 ms buckets (%.4f ms at %.3f s)", p.worst_ms[0], p.worst_end_s[0]);
    CHECK(close_to(p.worst_ms[1], 5000.0 / 399.0, 1e-9), "slowest five seconds at the end of the run (%.4f)", p.worst_ms[1]);
    CHECK(p.worst_ms[2] == 0.0, "no run lasted ten seconds: the stall split them (%.4f)", p.worst_ms[2]);
    CHECK(p.slow_frames == 6 && p.slow_memory_low == 1 && p.memory_low_frames == 1, "slow frames and the memory they had (%llu, %llu, %llu)",
          p.slow_frames, p.slow_memory_low, p.memory_low_frames);
    CHECK(p.kept == 6 && p.slow[0].interval_ms == 60.0 && p.slow[5].interval_ms == 40.0, "the slowest frames, slowest first (%u)", p.kept);
    CHECK(p.slow[5].timers[FM_T_GUEST_LIFTED] == 30.0 && p.slow[5].counters[FM_FILE_READS] == 2 && p.slow[5].memory_low &&
              close_to(p.slow[5].at_s, 7.24, 1e-9),
          "a slow frame keeps its own timers, counters, memory and time (%.3f s)", p.slow[5].at_s);
    CHECK(fm_format_pacing(&p, line, sizeof line) && strstr(line, "706 frames (+240 warm-up, +1 stalls: 947 frames in a level)") &&
              strstr(line, "50.00 ms 5 (0.71%)") && strstr(line, "5 s 12.53 ms") && strstr(line, "10 s n/a") &&
              strstr(line, "with memory low: 1 of 6"),
          "pacing line: %s", line);
    CHECK(p.within_budget.frames == 600 && p.over_budget.frames == 106 && close_to(p.over_budget.interval_ms, 2340.0, 1e-9) &&
              close_to(p.over_budget.timers[FM_T_GUEST_LIFTED], 30.0, 1e-9) && p.over_budget.counters[FM_FILE_READS] == 2 &&
              p.within_budget.counters[FM_FILE_READS] == 0,
          "frames inside and over the budget keep their own sums (%llu, %llu)", p.within_budget.frames, p.over_budget.frames);
    CHECK(fm_format_budget(&p, line, sizeof line) &&
              strstr(line, "inside 600 frames (85.0%) mean 10.00 ms | over 106 (15.0%) mean 22.08 ms") &&
              strstr(line, "lifted +0.28 ms, imports +0.05 ms, terrain +0.01 ms") && strstr(line, "file reads 0.0 -> 0.0") &&
              strstr(line, "mesh polygons left to the game 0.0 -> 2.0") && strstr(line, "impostors built 0.0 -> 1.0"),
          "budget line, the growth largest first: %s", line);
    fm_format_slow_frame(&p.slow[5], 6, line, sizeof line);
    CHECK(strstr(line, "slow frame #6 at 7.240 s: 40.00 ms") && strstr(line, "largest: lifted 30.00 ms, imports 5.00 ms, terrain 1.00 ms") &&
              strstr(line, "2 file reads (4.0 KB)") && strstr(line, "memory low, 500 MB available"),
          "slow frame line: %s", line);
    CHECK(!strstr(line, "on a processor"), "no processor time in a slow frame that read none: %s", line);
    {
        fm_slow_frame_t f = p.slow[5];
        f.timers[FM_T_GUEST_ON_CPU] = 12.5;
        fm_format_slow_frame(&f, 6, line, sizeof line);
        CHECK(strstr(line, " ms, guest thread on a processor 12.50 ms) | largest:") != NULL, "a slow frame's processor time: %s", line);
    }
    for (int i = 0; i < 10; i++) frame(70.0, 1);
    fm_pacing(&p);
    CHECK(p.kept == FM_SLOW_KEEP && p.slow[0].interval_ms == 70.0 && p.slow[FM_SLOW_KEEP - 1].interval_ms == 70.0,
          "the table stays bounded and keeps the slowest");
    frame(10.0, 0);
    frame(10.0, 1);
    fm_pacing(&p);
    CHECK(p.stall_frames == 1 && p.warmup_frames == 2 * FM_WARMUP_FRAMES + 1, "a menu frame is neither a stall nor counted; gameplay warms up again");
    start();
    fm_pacing(&p);
    CHECK(p.frames == 0 && p.kept == 0 && !fm_format_pacing(&p, line, sizeof line) && !fm_format_budget(&p, line, sizeof line),
          "reset clears the pacing and the budget split");
    for (unsigned i = 0; i < FM_WARMUP_FRAMES + 20; i++) frame(10.0, 1);
    fm_pacing(&p);
    CHECK(p.within_budget.frames == 20 && !p.over_budget.frames && !fm_format_budget(&p, line, sizeof line),
          "no frame over the budget: no budget line");
}

/* CPU polygons by the function that locked the screen, per gameplay frame inside and over the budget, costliest over it
 * first; families past the table's slots share its last one. */
static void test_cpu_polygon_families(void) {
    fm_pacing_t p;
    char line[1600];
    start();
    for (unsigned i = 0; i < FM_WARMUP_FRAMES; i++) frame(10.0, 1);
    fm_cpu_polygon(0x0056F400u, 600, 0.2);
    fm_cpu_polygon(0x0056F400u, 400, 0.2);
    frame(10.0, 1);
    fm_pacing(&p);
    CHECK(p.family_count == 1 && p.within_budget.families[0].polygons == 2 && !fm_format_families(&p, line, sizeof line),
          "inside the budget only: no families line (%u)", p.family_count);
    fm_cpu_polygon(0x0056F400u, 500, 0.25);
    fm_cpu_polygon(0x0056F400u, 300, 0.25);
    fm_cpu_polygon(0x005C37B0u, 100, 1.0);
    frame(20.0, 1);
    fm_pacing(&p);
    CHECK(fm_format_families(&p, line, sizeof line) &&
              strstr(line, "sub_005C37B0 0.0 -> 1.0 polygons (0 -> 100 px, 0.000 -> 1.000 ms); sub_0056F400 2.0 -> 2.0 polygons "
                           "(1000 -> 800 px, 0.400 -> 0.500 ms)"),
          "families line, costliest over the budget first: %s", line);
    for (unsigned i = 0; i < FM_FAMILIES + 2u; i++) fm_cpu_polygon(0x00400000u + i, 1, 0.001);
    frame(10.0, 1);
    fm_pacing(&p);
    CHECK(p.family_count == FM_FAMILIES && p.family[FM_FAMILIES - 1u] == 0 && p.family[FM_FAMILIES - 2u] == 0x00400000u + FM_FAMILIES - 4u &&
              p.within_budget.families[FM_FAMILIES - 1u].polygons == 5,
          "families past the slots go to the last one (%u, %llu)", p.family_count, p.within_budget.families[FM_FAMILIES - 1u].polygons);
    start();
    fm_pacing(&p);
    CHECK(!p.family_count && !fm_format_families(&p, line, sizeof line), "reset clears the families");
}

static void test_gpu_without_frames(void) {
    fm_summary_t s;
    start();
    fm_gpu_elapsed_sample(3.0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(s.frames == 0 && s.gpu_elapsed_samples == 1 && close_to(s.gpu_elapsed_ms, 3.0, 1e-9), "GPU samples are reported before any frame interval");
}

/* Timestamps are taken only while wanted, one frame at a time, and a slot whose results are not back is never reused:
 * that frame goes untimed instead of waiting. */
static void test_gpu_ring(void) {
    fm_gpu_ring_t r;
    int slot;
    memset(&r, 0, sizeof r);
    CHECK(fm_gpu_ring_next(&r, 0) == -1 && fm_gpu_ring_end(&r) == -1, "not wanted: no slot, nothing to end");
    slot = fm_gpu_ring_next(&r, 1);
    CHECK(slot == 0, "wanted: slot 0");
    fm_gpu_ring_opened(&r, slot);
    CHECK(fm_gpu_ring_next(&r, 1) == -1, "one timed frame at a time (a second BeginScene does not restart it)");
    CHECK(fm_gpu_ring_end(&r) == 0 && r.pending[0] && fm_gpu_ring_end(&r) == -1, "ended once, pending");
    for (int i = 1; i < FM_GPU_RING; i++) {
        slot = fm_gpu_ring_next(&r, 1);
        CHECK(slot == i, "slot %d", i);
        fm_gpu_ring_opened(&r, slot);
        fm_gpu_ring_end(&r);
    }
    CHECK(fm_gpu_ring_next(&r, 1) == -1, "every slot in flight: the frame goes untimed, nobody waits");
    fm_gpu_ring_collected(&r, 0);
    CHECK(fm_gpu_ring_next(&r, 1) == 0, "a collected slot is used again");
    CHECK(fm_gpu_ring_next(&r, 0) == -1, "switched off: no new timing");
    fm_gpu_ring_opened(&r, 0);
    CHECK(fm_gpu_ring_end(&r) == 0, "switching off never strands an open frame: its end is still written");
    fm_gpu_ring_opened(&r, 9);
    CHECK(r.open == 0 && fm_gpu_ring_end(&r) == -1, "an invalid slot is ignored");
}

/* F6 on both hosts: off, FPS, the performance overlay once a second has been measured, off. */
static void test_f6_text(void) {
    char text[512];
    int mode = FM_OVERLAY_OFF;
    start();
    CHECK(!fm_overlay_text(mode, "FPS: 60.0", text, sizeof text), "off: nothing drawn");
    mode = fm_overlay_next(mode);
    CHECK(fm_overlay_text(mode, "FPS: 60.0", text, sizeof text) && !strcmp(text, "FPS: 60.0"), "FPS: the shared counter text");
    mode = fm_overlay_next(mode);
    CHECK(fm_overlay_text(mode, "FPS: 60.0", text, sizeof text) && !strcmp(text, "FPS: 60.0"), "performance before a measured second: the counter");
    for (int i = 0; i < 101; i++) frame(10.0, 0);
    CHECK(fm_overlay_text(mode, "FPS: 60.0", text, sizeof text) && !strncmp(text, "FPS 100.0", 9) && strchr(text, '\n'), "performance: the overlay (%s)", text);
    mode = fm_overlay_next(mode);
    CHECK(mode == FM_OVERLAY_OFF && !fm_overlay_text(mode, "FPS: 60.0", text, sizeof text), "a third press: off");
    CHECK(!fm_overlay_text(FM_OVERLAY_FPS, NULL, text, sizeof text) && !fm_overlay_text(FM_OVERLAY_FPS, "x", text, 0), "no rate yet or no room: nothing");
}

static void test_detail_flag(void) {
    fm_set_detail(1);
    fm_reset();
    CHECK(fm_detail(), "a reset keeps the detail switch");
    fm_set_detail(0);
    CHECK(!fm_detail(), "detail off");
}

/* Log 451 (Vulkan, render thread, FIFO): the guest thread blocked for a swap-chain image inside its frame, and that wait
 * was reported as CPU time. */
static void test_swap_chain_wait_is_not_cpu(void) {
    fm_summary_t s;
    char line[1600];
    start();
    fm_set_render_thread(1);
    for (int i = 0; i < 10; i++) {
        fm_note_swap_wait(7.0);
        frame(23.0, 0);
    }
    fm_set_render_thread(0);
    fm_summary(FM_SCOPE_SESSION, &s);
    CHECK(close_to(s.cpu_ms, 16.0, 1e-9) && close_to(s.swap_wait_ms, 7.0, 1e-9), "CPU excludes the swap-chain wait (%.3f, %.3f)",
          s.cpu_ms, s.swap_wait_ms);
    fm_format_timing(&s, "session", line, sizeof line);
    CHECK(strstr(line, "swap-chain and frame-slot wait 7.00 ms") != NULL, "timing line: %s", line);
    start();
    frame(16.0, 0);
    fm_summary(FM_SCOPE_SESSION, &s);
    fm_format_timing(&s, "session", line, sizeof line);
    CHECK(!strstr(line, "swap-chain"), "a backend without that wait keeps the line it had: %s", line);
}

/* A slow frame says what the guest thread waited for, so a spike is told apart from CPU work. */
static void test_slow_frame_waits(void) {
    fm_pacing_t p;
    char line[1600];
    start();
    for (unsigned i = 0; i < FM_WARMUP_FRAMES; i++) frame(10.0, 1);
    fm_set_render_thread(1);
    fm_note_producer_wait(120.0);
    fm_note_pacing(5.0);
    fm_note_swap_wait(30.0);
    frame(175.0, 1);
    fm_set_render_thread(0);
    frame(10.0, 1);
    fm_pacing(&p);
    CHECK(p.kept == 1 && close_to(p.slow[0].interval_ms, 175.0, 1e-9), "the 175 ms frame is kept");
    CHECK(close_to(p.slow[0].queue_wait_ms, 120.0, 1e-9) && close_to(p.slow[0].pacing_wait_ms, 5.0, 1e-9) &&
              close_to(p.slow[0].swap_wait_ms, 30.0, 1e-9),
          "its waits are kept (%.2f, %.2f, %.2f)", p.slow[0].queue_wait_ms, p.slow[0].pacing_wait_ms, p.slow[0].swap_wait_ms);
    fm_format_slow_frame(&p.slow[0], 1, line, sizeof line);
    CHECK(strstr(line, "waited: queue 120.00 ms, pacing 5.00 ms, swap chain 30.00 ms") != NULL, "slow frame line: %s", line);
    start();
    for (unsigned i = 0; i < FM_WARMUP_FRAMES; i++) frame(10.0, 1);
    frame(50.0, 1);
    fm_pacing(&p);
    fm_format_slow_frame(&p.slow[0], 1, line, sizeof line);
    CHECK(!strstr(line, "waited:"), "a frame that waited for nothing keeps the line it had: %s", line);
}

/* Every renderer's slow-frame accounting reads which frames the gameplay scope counted (Vulkan logs said 0 of 0). */
static void test_last_frame_gameplay(void) {
    double interval = 0.0;
    unsigned counted = 0, slow = 0;
    start();
    for (unsigned i = 0; i < FM_WARMUP_FRAMES + 10u; i++) {
        frame(i % 2 ? 30.0 : 16.0, 1);
        if (fm_last_frame_gameplay(&interval)) {
            counted++;
            slow += interval > 25.0;
        }
    }
    CHECK(counted == 10u && slow == 5u, "gameplay frames after the warm-up: %u, over 25 ms: %u", counted, slow);
    frame(16.0, 0);
    CHECK(!fm_last_frame_gameplay(&interval) && close_to(interval, 16.0, 1e-9), "a menu frame is not gameplay");
}

int main(void) {
    test_uniform_frames();
    test_swap_chain_wait_is_not_cpu();
    test_slow_frame_waits();
    test_last_frame_gameplay();
    test_percentiles_and_lows();
    test_cpu_present_and_rendered();
    test_counters_and_timers();
    test_guest_split();
    test_flip_split();
    test_unknown_readback_share();
    test_gpu_textures();
    test_windows();
    test_gameplay();
    test_gpu_samples();
    test_sections();
    test_raster_sections_are_not_dead();
    test_gpu_stages();
    test_overlay_text_and_modes();
    test_log_summary();
    test_pacing();
    test_cpu_polygon_families();
    test_gpu_without_frames();
    test_gpu_ring();
    test_f6_text();
    test_detail_flag();
    printf("frame_metrics_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
