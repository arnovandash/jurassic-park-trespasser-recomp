#include "perf_sections.h"

#ifdef _WIN32
#include <windows.h>

static LONG64 s_ticks[PS_COUNT];
static LONG64 s_calls[PS_COUNT];

int64_t perf_section_begin(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void perf_section_end(perf_section_t section, int64_t begin) {
    InterlockedExchangeAdd64(&s_ticks[section], perf_section_begin() - begin);
    InterlockedIncrement64(&s_calls[section]);
}

double perf_section_ms(int64_t begin, int64_t end) {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return (double)(end - begin) * 1000.0 / (double)f.QuadPart;
}

double perf_section_total_ms(perf_section_t section) { return perf_section_ms(0, s_ticks[section]); }
#else
#include <time.h>

static int64_t s_ticks[PS_COUNT];
static int64_t s_calls[PS_COUNT];

int64_t perf_section_begin(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
}

void perf_section_end(perf_section_t section, int64_t begin) {
    __atomic_fetch_add(&s_ticks[section], perf_section_begin() - begin, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_calls[section], 1, __ATOMIC_RELAXED);
}

double perf_section_ms(int64_t begin, int64_t end) { return (double)(end - begin) / 1e6; }

double perf_section_total_ms(perf_section_t section) { return perf_section_ms(0, s_ticks[section]); }
#endif

void perf_section_commit(perf_section_t section, int64_t begin, int64_t end) {
    s_ticks[section] += end - begin;
    s_calls[section]++;
}

unsigned long long perf_section_calls(perf_section_t section) { return (unsigned long long)s_calls[section]; }

const char* perf_section_name(perf_section_t section) {
    static const char* const names[PS_COUNT] = { "UI loop (gamepad, overlay, debug menu, CE)", "objectives state",
                                                 "minimap state", "cheats state",
                                                 "HUD/debug overlay draw (minimap, compass, hints, panels)",
                                                 "AI system (CAISystem::Process, brains thinking)",
                                                 "terrain preparation (CQuadRootTIN::Update)",
                                                 "CPU polygons (DrawPolygon: setup, walkers, spans, Locks)",
                                                 "texture management (UploadPolygonArray)",
                                                 "physics: Anne's skeleton step (Pelvic_IDOF)",
                                                 "physics: dinosaurs' skeleton steps (Pelvic_IDOF)",
                                                 "CPU polygon Locks (box capture, lifted Lock, composite handover)",
                                                 "DrawPrimitive recording (one call in 8 timed, scaled)",
                                                 "DrawPrimitive replay (the batches, renderer submission included)" };
    return names[section];
}
