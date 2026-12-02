/* EnableWoodSapParticles over a fake particle table: which materials are added, with which definition, once per table, and only
 * inside a custom level that asks for them. No game data. */
#include "test_profile.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "guest_abi.h"
#include "guest_features.h"
#include "jpt_custom_level.h"
#include "jpt_level_features.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp;
double g_st[8];
int g_fp_top;
#ifdef RECOMP_X87_RING
double g_stbuf[X87_RING], *g_stp = g_stbuf + X87_RING / 2;
int64_t g_sti64buf[X87_RING], *g_sti64p = g_sti64buf + X87_RING / 2;
void recomp_x87_recentre(void) {}
#endif
uint16_t g_fpu_cw = 0x027F;
uint32_t g_cur_func, g_alias_entry;
uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;

#define GUEST_BASE 0x00400000u
#define GUEST_SIZE 0x00400000u
#define MATERIAL_HASH 0x0043DA80u
#define PARTICLES_ADD 0x00622800u
#define PARTICLES_LINK 0x00622880u
#define PARTICLES_FIND 0x00623830u
#define PARTICLES_MAP 0x007408B0u
#define HEADER 0x00750000u
#define KEPT 0x00760000u
#define SCRATCH 0x00770000u
#define ENTRIES 0x00780000u
#define ENTRY_SIZE 0x70u
#define MAX_LINKS 8

static unsigned long g_checks, g_failures;
static unsigned g_mask;
static int g_session = 1, g_refuse_add, g_refuse_find, g_clobber;
static int g_links, g_adds;
static uint32_t g_link_hash[MAX_LINKS], g_link_entry[MAX_LINKS];
static char g_log[8][160];
static int g_log_count;

#define CHECK(c)                                          \
    do {                                                  \
        g_checks++;                                       \
        if (!(c)) {                                       \
            g_failures++;                                 \
            printf("FAILED line %d: %s\n", __LINE__, #c); \
        }                                                 \
    } while (0)

void host_log(const char* tag, const char* fmt, ...) {
    va_list ap;
    (void)tag;
    if (g_log_count >= 8) return;
    va_start(ap, fmt);
    vsnprintf(g_log[g_log_count++], sizeof g_log[0], fmt, ap);
    va_end(ap);
}

static int logged(const char* text) {
    for (int i = 0; i < g_log_count; i++)
        if (strstr(g_log[i], text)) return 1;
    return 0;
}

unsigned jpt_custom_level_wood_sap(void) { return g_session ? g_mask : 0; }

uint32_t guest_keep(const void* data, uint32_t size) {
    static uint32_t next = KEPT;
    const uint32_t at = next;
    memcpy((void*)ADDR(at), data, size);
    next += (size + 15u) & ~15u;
    return at;
}

uint32_t guest_scratch(unsigned slot, uint32_t size) { return slot < 4 && size <= 0x1000u ? SCRATCH + slot * 0x1000u : 0; }

int guest_read32(uint32_t va, uint32_t* out) {
    if (!out || va < GUEST_BASE || va >= GUEST_BASE + GUEST_SIZE - 4u) return 0;
    *out = MEM32(va);
    return 1;
}

int guest_write32(uint32_t va, uint32_t value) {
    if (va < GUEST_BASE || va >= GUEST_BASE + GUEST_SIZE - 4u) return 0;
    MEM32(va) = value;
    return 1;
}

static uint32_t float_bits(float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    return bits;
}

static uint32_t hash_of(const char* name) {
    uint32_t h = 2166136261u;
    while (*name) h = (h ^ (uint8_t)*name++) * 16777619u;
    return h;
}

int guest_call(uint32_t va, uint32_t self, const uint32_t* args, int count, int pops, uint32_t* result) {
    if (g_clobber) g_eax = g_ebx = g_ecx = g_edx = g_esi = g_edi = g_ebp = 0xBADu;
    if (va == MATERIAL_HASH && count == 1 && pops) {
        if (result) *result = hash_of((const char*)ADDR(args[0]));
        return 1;
    }
    if (va == PARTICLES_FIND && self == PARTICLES_MAP && count == 2 && !pops) {
        uint32_t node = HEADER;
        if (g_refuse_find) return 0;
        for (int i = 0; i < g_links; i++)
            if (g_link_hash[i] == MEM32(args[1])) node = g_link_entry[i];
        MEM32(args[0]) = node;
        if (result) *result = args[0];
        return 1;
    }
    if (va == PARTICLES_ADD && count == 1 && pops) {
        const uint32_t entry = ENTRIES + (uint32_t)g_adds * ENTRY_SIZE;
        if (g_refuse_add) {
            if (result) *result = 0;
            return 1;
        }
        memcpy((void*)ADDR(entry), (const void*)ADDR(args[0]), 0x6Cu);
        g_adds++;
        if (result) *result = entry;
        return 1;
    }
    if (va == PARTICLES_LINK && count == 2 && pops && g_links < MAX_LINKS) {
        g_link_entry[g_links] = args[0];
        g_link_hash[g_links++] = args[1];
        return 1;
    }
    return 0;
}

static int linked(const char* material) {
    for (int i = 0; i < g_links; i++)
        if (g_link_hash[i] == hash_of(material)) return i;
    return -1;
}

/* The game's reset at a world load rebuilds the table without the host's entries. */
static void reset_table(void) {
    g_links = g_adds = 0;
    g_log_count = 0;
}

int main(void) {
    uint8_t* window;
    setvbuf(stdout, NULL, _IONBF, 0);
    test_profile_activate();
#ifdef _WIN32
    window = (uint8_t*)VirtualAlloc((void*)((uintptr_t)RECOMP_MEM_BASE + GUEST_BASE), GUEST_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!window) return 2;
#else
    window = (uint8_t*)mmap((void*)((uintptr_t)RECOMP_MEM_BASE + GUEST_BASE), GUEST_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (window == MAP_FAILED) return 2;
#endif
    (void)window;
    memset((void*)ADDR(GUEST_BASE), 0, GUEST_SIZE);
    MEM32(PARTICLES_MAP) = HEADER;

    /* Before the feature is installed nothing is added, whatever the level asks. */
    g_mask = JPT_WOOD_SAP_PARTICLES;
    ce_particles_level_ready(1);
    CHECK(g_adds == 0 && g_links == 0);
    ce_particles_install();

    /* Off, a failed load and a campaign level add nothing. */
    g_mask = 0;
    ce_particles_level_ready(1);
    CHECK(g_adds == 0 && g_log_count == 0);
    g_mask = JPT_WOOD_SAP_PARTICLES;
    ce_particles_level_ready(0);
    CHECK(g_adds == 0);
    g_session = 0;
    ce_particles_level_ready(1);
    CHECK(g_adds == 0);
    g_session = 1;

    /* Wood only: its definition, linked to its material. */
    g_mask = JPT_WOOD_PARTICLES;
    ce_particles_level_ready(1);
    CHECK(g_adds == 1 && linked("Wood") == 0 && linked("Sap") < 0 && logged("Wood particles: on"));
    {
        const uint32_t e = g_link_entry[0];
        CHECK(MEM32(e) == 0u && MEM32(e + 4u) == 0x00804000u && MEM32(e + 8u) == 0x100u);
        CHECK(MEM32(e + 0xCu) == float_bits(0.25f) && MEM32(e + 0x14u) == float_bits(5.0f) && MEM32(e + 0x34u) == float_bits(1.5707964f));
        CHECK(MEM32(e + 0x3Cu) == float_bits(20.0f) && MEM32(e + 0x60u) == float_bits(1.0f) && MEM32(e + 0x68u) == 0u);
    }

    /* The same table again: nothing twice. */
    ce_particles_level_ready(1);
    CHECK(g_adds == 1 && g_links == 1);

    /* Sap only, after a world load: its own definition, and Wood stays out. */
    reset_table();
    g_mask = JPT_SAP_PARTICLES;
    ce_particles_level_ready(1);
    CHECK(g_adds == 1 && linked("Sap") == 0 && linked("Wood") < 0 && logged("Sap particles: on"));
    {
        const uint32_t e = g_link_entry[0];
        CHECK(MEM32(e) == 2u && MEM32(e + 4u) == 0x00331A1Au && MEM32(e + 0x14u) == float_bits(1.0f) && MEM32(e + 0x30u) == float_bits(10.0f));
    }

    /* Both, after another world load; the level's registers stay as they were. */
    reset_table();
    g_mask = JPT_WOOD_SAP_PARTICLES;
    g_clobber = 1;
    g_eax = 0x11u, g_ebx = 0x22u, g_ecx = 0x33u, g_esi = 0x55u, g_edi = 0x66u, g_ebp = 0x77u;
    ce_particles_level_ready(1);
    g_clobber = 0;
    CHECK(g_adds == 2 && linked("Wood") >= 0 && linked("Sap") >= 0 && g_link_entry[0] != g_link_entry[1]);
    CHECK(g_eax == 0x11u && g_ebx == 0x22u && g_ecx == 0x33u && g_esi == 0x55u && g_edi == 0x66u && g_ebp == 0x77u);
    CHECK(!logged("particles: on"));

    /* A table that cannot be read or will not take them: logged, nothing linked. */
    reset_table();
    g_refuse_find = 1;
    ce_particles_level_ready(1);
    CHECK(g_adds == 0 && g_links == 0 && logged("Wood particles: the game's particle table could not be read") && logged("Sap particles: the game's particle table could not be read"));
    g_refuse_find = 0;
    reset_table();
    g_refuse_add = 1;
    ce_particles_level_ready(1);
    CHECK(g_links == 0 && logged("Wood particles: the game's particle table would not take them"));
    g_refuse_add = 0;

    g_log_count = 0;
    ce_particles_summary();
    CHECK(logged("added to the game's particle table 4 time(s)"));

    printf("ce_particles_tests: %lu checks, %lu failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
