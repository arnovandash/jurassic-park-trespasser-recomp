/* The 64-bit host's memory telemetry (src/linux/linux_memory.c): the host cache budget by RAM size, the low-memory
 * hysteresis, a reading of this process, the guest window and a stand-in renderer's video memory, and the once-a-second
 * sampling. Reads system counters only; no window, GPU, audio or game data. */
#include <stdio.h>
#include <string.h>

#include "guest_memory.h"
#include "linux_memory.h"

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

#define GIB (1ull << 30)
#define MIB (1ull << 20)

static void test_budget(void) {
    const struct {
        uint64_t ram, budget;
    } k[] = {
        { 2 * GIB, 512 * MIB }, { 8 * GIB, 512 * MIB }, { 16 * GIB, 1 * GIB },  { 32 * GIB, 2 * GIB },
        { 48 * GIB, 3 * GIB },  { 64 * GIB, 4 * GIB },  { 128 * GIB, 8 * GIB }, { 512 * GIB, 8 * GIB },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        CHECK(lx_memory_cache_budget(k[i].ram) == k[i].budget, "%llu GB of RAM: %llu MB (wanted %llu MB)",
              (unsigned long long)(k[i].ram / GIB), (unsigned long long)(lx_memory_cache_budget(k[i].ram) / MIB),
              (unsigned long long)(k[i].budget / MIB));
    CHECK(lx_memory_cache_budget(0) == LX_CACHE_BUDGET_FLOOR, "an unknown RAM size gets the floor");
    CHECK(lx_memory_budget_now(64 * GIB, 1) == LX_CACHE_BUDGET_FLOOR && lx_memory_budget_now(64 * GIB, 0) == 4 * GIB,
          "the floor while memory is low");
}

static void test_low(void) {
    const uint64_t total = 32 * GIB; /* a tenth is 3.2 GB: the 2 GB cap applies, leaving at 3 GB */
    CHECK(!lx_memory_low(0, 2 * GIB, total), "2 GB available of 32 GB is not low");
    CHECK(lx_memory_low(0, 2 * GIB - 1, total), "below 2 GB is");
    CHECK(lx_memory_low(1, 2 * GIB + 512 * MIB, total), "and stays low until 3 GB are free again");
    CHECK(!lx_memory_low(1, 3 * GIB, total), "3 GB ends it");
    CHECK(!lx_memory_low(0, 2 * GIB + 512 * MIB, total), "the band between does not start it");
    CHECK(lx_memory_low(0, 800 * MIB, 8 * GIB) && !lx_memory_low(1, 1300 * MIB, 8 * GIB), "8 GB: a tenth, and 1.5 times it");
}

static int s_gpu_calls;
static int fake_gpu(uint64_t* budget, uint64_t* usage) {
    s_gpu_calls++;
    *budget = 6 * GIB;
    *usage = 1536 * MIB;
    return 1;
}
static int no_gpu(uint64_t* budget, uint64_t* usage) {
    *budget = 123;
    *usage = 456;
    return 0;
}

static void test_read(void) {
    lx_memory_t m;
    char line[640];
    uint32_t block = gm_heap_alloc(100000, 1);
    CHECK(block != 0, "a guest heap block");
    CHECK(lx_memory_read(&m, fake_gpu), "this system's RAM is read");
    CHECK(m.ram_total > 256 * MIB && m.ram_available <= m.ram_total, "RAM %llu MB, %llu MB available",
          (unsigned long long)(m.ram_total / MIB), (unsigned long long)(m.ram_available / MIB));
    CHECK(m.process > 0 && m.process_peak >= m.process && m.process_private > 0, "this process: %llu KB resident, peak %llu KB, %llu KB private",
          (unsigned long long)(m.process >> 10), (unsigned long long)(m.process_peak >> 10), (unsigned long long)(m.process_private >> 10));
    CHECK(m.guest.heap_blocks >= 1 && m.guest.heap_bytes >= 100000 && m.guest.reserved >= m.guest.heap_bytes && m.guest.regions >= 1,
          "the guest window and heap (%u blocks, %llu bytes)", m.guest.heap_blocks, (unsigned long long)m.guest.heap_bytes);
    CHECK(m.gpu_budget == 6 * GIB && m.gpu_usage == 1536 * MIB, "the renderer's video memory");
    lx_memory_format(&m, 0, line, sizeof line);
    CHECK(strstr(line, "video memory 1536 MB used of a 6144 MB budget") != NULL && strstr(line, "host cache budget") != NULL,
          "the line (%s)", line);
    CHECK(lx_memory_read(&m, no_gpu) && m.gpu_budget == 0 && m.gpu_usage == 0, "a renderer that cannot tell leaves 0");
    lx_memory_format(&m, 1, line, sizeof line);
    CHECK(strstr(line, "video memory n/a") != NULL && strstr(line, "available (low)") != NULL, "n/a and low (%s)", line);
    CHECK(lx_memory_read(&m, NULL) && m.gpu_budget == 0, "no renderer");
    gm_heap_free(block);
}

static void test_sampling(void) {
    lx_memory_reset();
    s_gpu_calls = 0;
    lx_memory_frame(5000.0, fake_gpu);
    lx_memory_frame(5400.0, fake_gpu);
    lx_memory_frame(5999.0, fake_gpu);
    CHECK(lx_memory_samples() == 1 && s_gpu_calls == 1, "one sample a second (%u)", lx_memory_samples());
    lx_memory_frame(6000.0, fake_gpu);
    lx_memory_frame(9000.0, NULL);
    CHECK(lx_memory_samples() == 3 && s_gpu_calls == 2, "then the next (%u)", lx_memory_samples());
    lx_memory_log_summary();
    lx_memory_reset();
    CHECK(lx_memory_samples() == 0, "a reset starts over");
}

int main(void) {
    test_budget();
    test_low();
    if (!gm_init(0, 0)) {
        printf("cannot reserve the guest window\n");
        return 2;
    }
    test_read();
    test_sampling();
    gm_shutdown();
    printf("linux_memory_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
