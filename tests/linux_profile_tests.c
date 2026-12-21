/* The 64-bit host's sampling profile (src/linux/linux_guest_profile.c): the bounded hit tables and their top lists, the
 * work groups of Build 116 addresses, and a short sampled run of lifted functions written with the lifter's macros: time
 * in a function, in an import and with the machine released lands where it was spent; on Windows the native stack gives
 * the caller inclusive samples. The modes (off, light, detailed), the adaptive hold pace and the slow-frame count. No window,
 * audio or game data. */
#include <stdio.h>
#include <string.h>

#include "guest_memory.h"
#include "jpt_sync.h"
#include "linux_guest_profile.h"
#include "linux_hle.h"
#include "linux_profile_guest.h"
#include "linux_spine.h"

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

static void test_tables(void) {
    lx_profile_slot_t table[16], top[4];
    uint32_t hits[6] = { 3, 9, 0, 9, 1, 4 };
    unsigned n, added = 0;
    memset(table, 0, sizeof table);
    CHECK(lx_profile_add(table, 16, 7, 1, 2) && lx_profile_add(table, 16, 7, 1, 3), "the same pair is added to");
    CHECK(lx_profile_add(table, 16, 7, 2, 1), "another pair with the same first key has its own slot");
    for (uint32_t k = 100; k < 140; k++) added += (unsigned)lx_profile_add(table, 16, k, 0, 1);
    CHECK(added == 14, "a full table refuses new pairs (%u added of 40)", added);
    CHECK(!lx_profile_add(table, 16, 999, 0, 1), "a full table stays full");
    CHECK(lx_profile_add(table, 16, 7, 1, 1), "a pair already there is still counted when the table is full");
    n = lx_profile_top_slots(table, 16, top, 4);
    CHECK(n == 4 && top[0].a == 7 && top[0].b == 1 && top[0].hits == 6, "the largest pair first (%u: %u/%u %u)", n, top[0].a,
          top[0].b, top[0].hits);
    CHECK(top[1].a == 7 && top[1].b == 2 && top[2].a == 100 && top[3].a == 101, "ties by the smaller key (%u %u %u)", top[1].a,
          top[2].a, top[3].a);
    n = lx_profile_top_array(hits, 6, top, 3);
    CHECK(n == 3 && top[0].a == 1 && top[1].a == 3 && top[2].a == 5, "array top: 9 (index 1), 9 (index 3), 4 (index 5)");
    n = lx_profile_top_array(hits + 2, 1, top, 3);
    CHECK(n == 0, "no entry without hits (%u)", n);
}

static void test_top_capacities(void) {
    static const uint32_t hits[6] = { 3, 9, 0, 9, 1, 4 };
    static const uint32_t order[5] = { 1, 3, 5, 0, 4 };
    lx_profile_slot_t table[16], from_array[8], from_table[8];
    memset(table, 0, sizeof table);
    for (uint32_t i = 0; i < 6; i++)
        if (hits[i]) lx_profile_add(table, 16, i, 0, hits[i]);
    for (unsigned n = 0; n < 8; n++) {
        unsigned want = n < 5u ? n : 5u, got_array, got_table;
        memset(from_array, 0xEE, sizeof from_array);
        memset(from_table, 0xEE, sizeof from_table);
        got_array = lx_profile_top_array(hits, 6, from_array, n);
        got_table = lx_profile_top_slots(table, 16, from_table, n);
        CHECK(got_array == want && got_table == want, "capacity %u: %u and %u entries, expected %u", n, got_array, got_table, want);
        for (unsigned i = 0; i < want; i++)
            CHECK(from_array[i].a == order[i] && from_array[i].hits == hits[order[i]] && from_table[i].a == order[i] &&
                      from_table[i].hits == hits[order[i]],
                  "capacity %u, entry %u: %u and %u, expected %u", n, i, from_array[i].a, from_table[i].a, order[i]);
        CHECK(from_array[want].hits == 0xEEEEEEEEu && from_table[want].hits == 0xEEEEEEEEu,
              "capacity %u: nothing past the entries is written", n);
    }
}

static void test_groups(void) {
    static const struct {
        uint32_t va;
        const char* group;
    } cases[] = { { 0x00488100u, "geometry" },
                  { 0x004A6E00u, "visibility and clipping" },
                  { 0x0047C000u, "terrain" },
                  { 0x004CF000u, "physics" },
                  { 0x004DDEB4u, "collision" },
                  { 0x00544000u, "impostor generation" },
                  { 0x0050F000u, "texture handling" },
                  { 0x00549000u, "software rasterization" },
                  { 0x00626B70u, "C runtime and floating point" },
                  { 0x0060F000u, "water" },
                  { 0x00401000u, "other" } };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++)
        CHECK(!strcmp(lx_profile_group(cases[i].va), cases[i].group), "%08X: %s, expected %s", cases[i].va,
              lx_profile_group(cases[i].va), cases[i].group);
}

int64_t jpt_rq_now_ns(void);

/* Host work, a guest callback and a blocking wait, each for args[0] ms. */
static uint64_t host_busy(const uint32_t* args, void* user) {
    lx_blocking_t b;
    int64_t end = jpt_rq_now_ns() + (int64_t)args[0] * 1000000;
    volatile uint32_t work = 0;
    (void)user;
    while (jpt_rq_now_ns() < end) work++;
    lx_call_guest(PROFILE_SPIN, LX_STDCALL, 1, &args[0], 0, NULL);
    lx_blocking_begin(&b);
    jpt_sleep_ms(args[0]);
    lx_blocking_end(&b);
    return 0;
}

static void test_modes(void) {
    CHECK(lx_profile_mode_parse(NULL) == LX_PROFILE_LIGHT && lx_profile_mode_parse("") == LX_PROFILE_LIGHT, "light unless asked");
    CHECK(lx_profile_mode_parse("off") == LX_PROFILE_OFF && lx_profile_mode_parse("0") == LX_PROFILE_OFF &&
              lx_profile_mode_parse("OFF") == LX_PROFILE_OFF,
          "off");
    CHECK(lx_profile_mode_parse("Light") == LX_PROFILE_LIGHT && lx_profile_mode_parse("1") == LX_PROFILE_LIGHT, "light");
    CHECK(lx_profile_mode_parse("detailed") == LX_PROFILE_DETAILED && lx_profile_mode_parse("full") == LX_PROFILE_DETAILED &&
              lx_profile_mode_parse("2") == LX_PROFILE_DETAILED,
          "detailed");
    CHECK(lx_profile_mode_parse("lightly") == -1 && lx_profile_mode_parse("of") == -1, "anything else is refused");
}

static void test_pace(void) {
    lx_profile_pace_t p;
    unsigned due = 0;
    lx_profile_pace_init(&p, LX_PROFILE_LIGHT_EVERY);
    for (int i = 0; i < 100; i++) due += (unsigned)lx_profile_pace_due(&p);
    CHECK(due == 10, "light: one tick in ten (%u of 100)", due);
    CHECK(lx_profile_pace_note(&p, 1, 2e6) && p.every == 20 && p.backoffs == 1, "a 2 ms hold doubles the interval (%u)", p.every);
    for (int i = 0; i < 10; i++) lx_profile_pace_note(&p, 1, 5e6);
    CHECK(p.every == LX_PROFILE_EVERY_MAX && p.backoffs == 5, "up to %u ticks (%u, %u back-offs)", LX_PROFILE_EVERY_MAX, p.every,
          p.backoffs);
    for (unsigned i = 0; i + 1 < LX_PROFILE_FAST_STREAK; i++) lx_profile_pace_note(&p, 1, 30e3);
    lx_profile_pace_note(&p, 1, 500e3);
    lx_profile_pace_note(&p, 1, 30e3);
    CHECK(p.every == LX_PROFILE_EVERY_MAX, "a hold that is neither short nor long breaks the streak (%u)", p.every);
    for (unsigned i = 0; i + 1 < LX_PROFILE_FAST_STREAK; i++) lx_profile_pace_note(&p, 1, 30e3);
    CHECK(p.every == LX_PROFILE_EVERY_MAX / 2, "a full streak of short holds halves it (%u)", p.every);
    for (unsigned i = 0; i < 4 * LX_PROFILE_FAST_STREAK; i++) lx_profile_pace_note(&p, 1, 30e3);
    CHECK(p.every == LX_PROFILE_LIGHT_EVERY, "back to the base and never below (%u)", p.every);
    for (unsigned i = 0; i + 1 < LX_PROFILE_FAIL_LIMIT; i++) lx_profile_pace_note(&p, 0, 0.0);
    lx_profile_pace_note(&p, 1, 30e3);
    CHECK(p.every == LX_PROFILE_LIGHT_EVERY && p.fails == 0, "a read ends a run of failures");
    for (unsigned i = 0; i < LX_PROFILE_FAIL_LIMIT; i++) lx_profile_pace_note(&p, 0, 0.0);
    due = 0;
    for (int i = 0; i < 100; i++) due += (unsigned)lx_profile_pace_due(&p);
    CHECK(p.every == 0 && due == 0, "%u failed holds in a row stop them (%u due)", LX_PROFILE_FAIL_LIMIT, due);
    lx_profile_pace_init(&p, 1);
    due = 0;
    for (int i = 0; i < 20; i++) due += (unsigned)lx_profile_pace_due(&p);
    CHECK(due == 20, "detailed: every tick (%u of 20)", due);
}

static void test_hold_buckets(void) {
    const struct {
        double ns;
        unsigned bucket;
    } k[] = { { 5e3, 0 }, { 10e3, 1 }, { 30.4e3, 2 }, { 60e3, 3 }, { 120e3, 4 }, { 999e3, 5 }, { 1e6, 6 }, { 50.8e6, 7 } };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        CHECK(lx_profile_hold_bucket(k[i].ns) == k[i].bucket, "%.1f us: bucket %u (wanted %u)", k[i].ns / 1e3,
              lx_profile_hold_bucket(k[i].ns), k[i].bucket);
}

static void test_light_run(void) {
    lx_profile_counts_t spin;
    uint32_t ms = 100;
    lx_profile_force_mode(LX_PROFILE_LIGHT);
    lx_profile_start();
    lx_profile_frame(0);
    jpt_sleep_ms(30);
    lx_profile_frame(0);
    lx_profile_frame(0);
    lx_call_guest(PROFILE_OUTER, LX_STDCALL, 1, &ms, 0, NULL);
    lx_call_guest(PROFILE_CALLS_IMPORT, LX_STDCALL, 1, &ms, 0, NULL);
    lx_profile_stop();
    CHECK(lx_profile_last(PROFILE_SPIN, &spin) && spin.mode == LX_PROFILE_LIGHT, "a light session");
    CHECK(spin.samples >= 40 && spin.self > 10, "every tick reads the published state (%u samples, %u self)", spin.samples, spin.self);
    CHECK(spin.frames == 2 && spin.slow_frames == 1, "a 30 ms frame is slow, the next is not (%llu frames, %llu slow)",
          (unsigned long long)spin.frames, (unsigned long long)spin.slow_frames);
    CHECK(spin.native_attempts == spin.native_samples + spin.native_failed, "every hold is read or failed (%u, %u, %u)",
          spin.native_attempts, spin.native_samples, spin.native_failed);
#if defined(_WIN32)
    CHECK(spin.native_samples >= 2 && spin.native_attempts <= spin.samples / 5, "light holds the thread about one tick in ten (%u of %u)",
          spin.native_attempts, spin.samples);
#else
    CHECK(spin.native_attempts == 0, "Linux never holds the thread (%u)", spin.native_attempts);
#endif
}

static void test_off(void) {
    lx_profile_counts_t spin;
    uint32_t ms = 10;
    lx_profile_force_mode(LX_PROFILE_OFF);
    lx_profile_start();
    lx_profile_frame(0);
    lx_call_guest(PROFILE_OUTER, LX_STDCALL, 1, &ms, 0, NULL);
    lx_profile_stop();
    CHECK(!lx_profile_last(PROFILE_SPIN, &spin) && spin.samples == 0, "off: no sampler and no session");
}

static void test_sampled_run(void) {
    lx_profile_counts_t spin, outer, calls;
    uint32_t ms = 100;
    lx_profile_force_mode(LX_PROFILE_DETAILED);
    lx_profile_start();
    lx_call_guest(PROFILE_OUTER, LX_STDCALL, 1, &ms, 0, NULL);
    lx_call_guest(PROFILE_CALLS_IMPORT, LX_STDCALL, 1, &ms, 0, NULL);
    lx_profile_stop();
    CHECK(lx_profile_last(PROFILE_SPIN, &spin) && lx_profile_last(PROFILE_OUTER, &outer) &&
              lx_profile_last(PROFILE_CALLS_IMPORT, &calls),
          "the session is kept after the stop");
    CHECK(spin.mode == LX_PROFILE_DETAILED && spin.samples >= 40, "a sample every 5 ms over about 400 ms (%u)", spin.samples);
    CHECK(spin.self >= spin.state[0] / 2 && spin.self > 10, "the spinning function has the lifted samples (%u of %u)", spin.self,
          spin.state[0]);
    CHECK(outer.self <= spin.self / 4, "its caller only calls (%u self samples)", outer.self);
    CHECK(spin.self >= 20, "a guest callback of an import counts as lifted code (%u)", spin.self);
    CHECK(spin.state[1] >= 8 && spin.top_import == g_profile_import_thunk, "host work in an import (%u samples, thunk %08X)",
          spin.state[1], spin.top_import);
    CHECK(spin.state[3] >= 8, "a blocking wait releases the machine (%u samples)", spin.state[3]);
    CHECK(spin.state[2] == 0, "no other guest thread (%u)", spin.state[2]);
#if defined(_WIN32)
    CHECK(spin.native_samples >= spin.samples / 2, "the instruction pointer is read on Windows (%u of %u)", spin.native_samples,
          spin.samples);
    CHECK(spin.native >= spin.self / 2, "the instruction pointer is in the spinning function (%u)", spin.native);
    CHECK(outer.inclusive >= spin.self / 4, "its caller is on the native stack (%u inclusive samples)", outer.inclusive);
    CHECK(calls.inclusive >= spin.self / 4, "so is the lifted caller of the import (%u inclusive samples)", calls.inclusive);
#else
    CHECK(spin.native_samples == 0 && outer.inclusive == 0, "Linux reads published state only");
#endif
    lx_profile_stop();
    CHECK(lx_profile_last(PROFILE_SPIN, &spin) && spin.samples >= 40, "a second stop changes nothing");
    lx_profile_start();
    lx_profile_stop();
    CHECK(lx_profile_last(PROFILE_SPIN, &spin) && spin.samples < 10, "a new run starts a new session (%u)", spin.samples);
}

int main(void) {
    static lx_entry_t entries[3];
    lx_table_t table;
    lx_thread_t* t;
    test_tables();
    test_top_capacities();
    test_groups();
    test_modes();
    test_pace();
    test_hold_buckets();
    if (!gm_init(0, 0) || !ht_init()) {
        printf("cannot reserve the guest window\n");
        return 2;
    }
    entries[0].va = PROFILE_SPIN, entries[0].fn = profile_spin;
    entries[1].va = PROFILE_OUTER, entries[1].fn = profile_outer;
    entries[2].va = PROFILE_CALLS_IMPORT, entries[2].fn = profile_calls_import;
    table.entries = entries;
    table.count = 3;
    lx_spine_init(table, (lx_table_t){ NULL, 0 });
    hle_init(NULL, 0x00400000u, "C:\\trespass.exe");
    g_profile_import_thunk = ht_register("test!busy", host_busy, 1, HT_STDCALL, NULL);
    t = lx_thread_new(1024 * 1024);
    lx_thread_attach(t);
    test_sampled_run();
    test_light_run();
    test_off();
    lx_profile_force_mode(-1);
    lx_thread_detach();
    lx_thread_free(t);
    hle_shutdown();
    gm_shutdown();
    printf("linux_profile_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
