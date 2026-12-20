/* The normal log's performance summary (src/linux/linux_telemetry.c): its two lines and what it names as the limit. */
#include <stdio.h>
#include <string.h>

#include "linux_processor.h"
#include "linux_telemetry.h"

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

static fm_summary_t summary(double frame, double cpu, double present, double gpu) {
    fm_summary_t s;
    memset(&s, 0, sizeof s);
    s.frames = 1000;
    s.seconds = frame;
    s.avg_ms = frame;
    s.fps = 1000.0 / frame;
    s.low1_fps = 500.0 / frame;
    s.max_ms = 3.0 * frame;
    s.cpu_ms = cpu;
    s.present_ms = present;
    s.gpu_elapsed_ms = gpu;
    s.gpu_elapsed_samples = gpu > 0.0 ? 900 : 0;
    return s;
}

static void test_limits(void) {
    fm_summary_t s = summary(25.0, 24.5, 0.5, 8.0);
    CHECK(lx_telemetry_limit(&s, 0) == LX_LIMIT_PROCESSOR, "a game thread busy all frame");
    CHECK(lx_telemetry_limit(&s, 1) == LX_LIMIT_PROCESSOR, "with VSync too, when the frame rate never reaches it");
    s = summary(25.0, 6.0, 19.0, 24.0);
    CHECK(lx_telemetry_limit(&s, 0) == LX_LIMIT_CARD, "a game thread waiting for a busy card");
    CHECK(lx_telemetry_limit(&s, 1) == LX_LIMIT_CARD, "with VSync too, when the card needs the whole frame");
    s = summary(16.67, 6.0, 10.67, 5.0);
    CHECK(lx_telemetry_limit(&s, 1) == LX_LIMIT_PACING, "both idle: VSync or the FPS limit");
    s.gpu_elapsed_samples = 0;
    CHECK(lx_telemetry_limit(&s, 1) == LX_LIMIT_PACING && lx_telemetry_limit(&s, 0) == LX_LIMIT_CARD, "a card that was not timed");
    s = summary(25.0, 6.0, 1.0, 9.0);
    s.threaded_frames = 1000;
    s.timer_ms[FM_T_RENDER_EXEC] = 24.5;
    CHECK(lx_telemetry_limit(&s, 0) == LX_LIMIT_PROCESSOR, "a game thread waiting for a busy render thread");
    s.gpu_samples = 900;
    s.gpu_ms = 24.0;
    CHECK(lx_telemetry_limit(&s, 0) == LX_LIMIT_CARD, "unless the card is busy as well; its own time goes before the elapsed one");
}

static void test_result_line(void) {
    fm_summary_t s = summary(25.0, 24.5, 0.5, 8.0);
    fm_pacing_t p;
    char line[512];
    memset(&p, 0, sizeof p);
    p.frames = 1000;
    p.over[0] = 750;
    p.memory_low_frames = 100;
    CHECK(lx_telemetry_format_result(&s, &p, 0, line, sizeof line) &&
              !strcmp(line, "result: 25 s of gameplay, 40.0 FPS on average, 1% low 20.0 FPS, slowest frame 75 ms, 75.0% of the frames under 60 FPS, "
                            "10.0% with memory low | limited by the processor: game thread 24.50 ms of a 25.00 ms frame, graphics card at most 8.00 ms"),
          "result line: %s", line);
    s = summary(25.0, 6.0, 19.0, 0.0);
    CHECK(lx_telemetry_format_result(&s, &p, 0, line, sizeof line) && strstr(line, "limited by the graphics card") &&
              strstr(line, "graphics card not measured"), "an untimed card: %s", line);
    s.frames = 0;
    CHECK(!lx_telemetry_format_result(&s, &p, 0, line, sizeof line) && !line[0], "no gameplay, no result");
    s.frames = 1;
    CHECK(lx_telemetry_format_result(&s, &p, 0, line, 16) && strlen(line) == 15, "a short buffer is cut, never overrun");
    CHECK(!lx_telemetry_format_result(&s, &p, 0, line, 0), "no room at all");
}

static void test_machine_line(void) {
    lx_machine_t m;
    char line[640], name[64];
    memset(&m, 0, sizeof m);
    m.renderer = "Vulkan";
    m.card = "Old Card 620";
    m.processor = "Small Processor";
    m.threads = 4;
    m.ambient_occlusion = "Off";
    m.world_detail = "standard";
    m.fps_limit = "60";
    m.ram_total = 8ull << 30;
    m.video_memory = 1536ull << 20;
    m.width = 1280;
    m.height = 720;
    m.msaa = 4;
    m.vsync = 1;
    lx_telemetry_format_machine(&m, line, sizeof line);
    CHECK(!strcmp(line, "system: Vulkan on Old Card 620 (1.5 GB of video memory for the game) | processor Small Processor, 4 threads | RAM 8.0 GB | "
                        "picture 1280x720, MSAA 4x, Ambient Occlusion Off, World Detail standard, VSync on, FPS limit 60"),
          "machine line: %s", line);
    m.ram_total = m.video_memory = 0;
    m.msaa = 1;
    m.vsync = 0;
    lx_telemetry_format_machine(&m, line, sizeof line);
    CHECK(strstr(line, "Vulkan on Old Card 620 | ") && strstr(line, "RAM unknown") && strstr(line, "MSAA off") && strstr(line, "VSync off"),
          "what is unknown or off: %s", line);
    lx_processor_name(name, sizeof name);
    CHECK(name[0] && name[0] != ' ' && name[strlen(name) - 1] != ' ', "the processor's name without padding (\"%s\")", name);
}

int main(void) {
    test_limits();
    test_result_line();
    test_machine_line();
    printf("linux_telemetry_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
