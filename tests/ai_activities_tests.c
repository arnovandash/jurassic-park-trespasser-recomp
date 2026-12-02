/* ActJump and ActDie over a fake guest: the two activity objects, their vtables and fields, activation, the jump's
 * physics request, its influence test and the dying vocal. No game data. */
#include "test_profile.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest_abi.h"
#include "guest_features.h"
#include "host_code.h"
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
#define AI_SYSTEM 0x0066E77Cu
#define AI_BLOCK 0x00680000u
#define VOCAL_VTABLE 0x00647F64u
#define BRAIN 0x00600000u
#define PLACEHOLDER 0x00610000u
#define BASE_VTABLE 0x00611000u
#define SELF 0x00620000u
#define OWNER 0x00630000u
#define OWNER_VTABLE 0x00631000u
#define WORLDVIEW 0x00640000u
#define HEADER 0x00650000u
#define NODE 0x00651000u
#define NIL 0x00652000u
#define NEXT_NODE 0x00653000u
#define INFLUENCE (NODE + 0x10u)
#define RESULT 0x00660000u
#define FEEL 0x00661000u
#define STACK 0x00670000u
#define SCRATCH 0x00700000u
#define POSITION_FN 0x00710000u
#define DEAD_FN 0x00711000u
#define VOCAL_FN 0x00712000u
#define ADD_FN 0x00421000u
#define CLOSEST_FN 0x0042C460u
#define CLOBBER_FN 0x00713000u
#define LOAD_FN 0x00714000u
#define ACTIVITIES 0x14u
#define EAT_DIE 13
#define EAT_JUMP 15
#define ACT_FLAGS 0x34u
#define ACT_THRESHOLD 0x28u
#define ACT_REQUIRED 0x3Cu
#define ACT_USED 0x40u
#define ACT_CAN 0x44u
#define ACT_GIVE_UP 0x48u
#define ACT_FEELINGS 0x4u
#define ACT_MOUTH_KIND 0x5Cu
#define ACT_MOUTH_MAX 0x60u
#define ACT_MOUTH_SPEED 0x6Cu
#define ACT_HEAD_COCK 0x70u
#define ACT_WAIT 0x74u
#define INFLUENCE_TO_TARGET 0x2F8u
#define VF_DEAD 0x1FCu
#define VF_POSITION 0x20u

static unsigned long g_checks, g_failures;
static unsigned long long g_mask = JPT_AI_ACT_DIE | JPT_AI_ACT_JUMP;
static int g_session = 1, g_dead, g_vocal, g_closest_calls;
static float g_closest = 2.5f;
static float g_position[3] = {0.0f, 0.0f, 0.0f};
static int g_install_calls;
static char g_log[256];

void ai_activities_brain_hook(void);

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
    va_start(ap, fmt);
    vsnprintf(g_log, sizeof g_log, fmt, ap);
    va_end(ap);
}

int jpt_custom_level_active(void) { return g_session; }
unsigned long long jpt_custom_level_ai_activities(void) { return g_mask; }
const char* jpt_custom_level_end_game_name(void) { return ""; }
int jpt_custom_level_begin_ending(const char* name) { (void)name; return 0; }
void jpt_custom_level_end_ending(void) {}
int jpt_custom_level_ending_active(void) { return 0; }

uint32_t guest_scratch(unsigned slot, uint32_t size) {
    static uint32_t next = SCRATCH;
    uint32_t at = next;
    (void)slot;
    next += (size + 15u) & ~15u;
    return at;
}

uint32_t guest_persist(uint32_t size) {
    static uint32_t next = SCRATCH + 0x10000u;
    uint32_t at = next;
    next += (size + 15u) & ~15u;
    memset((void*)ADDR(at), 0, size);
    return at;
}

int guest_read32(uint32_t va, uint32_t* out) {
    if (!out) return 0;
    *out = MEM32(va);
    return 1;
}

int guest_call(uint32_t va, uint32_t self, const uint32_t* args, int count, int pops, uint32_t* result) {
    (void)self, (void)pops, (void)count;
    if (va == POSITION_FN) {
        float* at = (float*)ADDR(args[0]);
        at[0] = g_position[0], at[1] = g_position[1], at[2] = g_position[2];
        if (result) *result = args[0];
        return 1;
    }
    if (va == DEAD_FN) {
        if (result) *result = (uint32_t)g_dead;
        return 1;
    }
    if (va == VOCAL_FN) {
        g_vocal++;
        return 1;
    }
    if (va == ADD_FN) {
        g_install_calls++;
        if (result) *result = args[0];
        return 1;
    }
    if (va == CLOSEST_FN && (self == INFLUENCE || self == NEXT_NODE + 0x10u) && count == 2 && MEMF(args[1]) == g_position[0]) {
        g_closest_calls++;
        MEMF(args[0]) = g_closest;
        MEMF(args[0] + 4u) = MEMF(args[0] + 8u) = 0.0f;
        if (result) *result = args[0];
        return 1;
    }
    if (va == LOAD_FN && count == 1) {
        MEM32(self + ACT_THRESHOLD) = MEM32(args[0]);
        MEM32(self + ACT_FLAGS) = MEM32(args[0] + 4u);
        MEM32(self + ACT_CAN) = MEM32(args[0] + 8u);
        MEM32(self + ACT_GIVE_UP) = MEM32(args[0] + 12u);
        if (result) *result = args[0] + 16u;
        return 1;
    }
    if (va == CLOBBER_FN) {
        g_eax = 0xC0DEu, g_ebx = g_ecx = g_edx = g_esi = g_edi = g_ebp = 0xBADu;
        g_flag_k = g_flag_a = g_flag_b = g_flag_cf = 9u;
        if (result) *result = g_eax;
        return 1;
    }
    return 0;
}

int guest_call_virtual(uint32_t self, uint32_t slot, const uint32_t* args, int count, uint32_t* result) {
    uint32_t vtable = MEM32(self);
    return guest_call(MEM32(vtable + slot), self, args, count, 0, result);
}

static int host_range(uint32_t fn) { return fn >= JPT_HOST_CODE_BASE && fn < JPT_HOST_CODE_BASE + JPT_HOST_CODE_MAX * 16u; }

int main(void) {
    uint32_t die_vtable, jump_vtable, die, jump;
    recomp_func_t fn;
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
    MEM32(AI_SYSTEM) = AI_BLOCK;
    MEMF(AI_BLOCK + 0x3178u) = 1.0f;
    MEM32(AI_BLOCK + 0x31B8u) = BRAIN;
    MEM32(BRAIN + 0x8u) = WORLDVIEW;
    MEM32(WORLDVIEW + 0x4u) = HEADER;
    MEM32(WORLDVIEW + 0x8u) = 1;
    MEM32(BRAIN + 0x11Cu) = OWNER;
    MEM32(OWNER) = OWNER_VTABLE;
    MEM32(OWNER_VTABLE + VF_POSITION) = POSITION_FN;
    MEM32(OWNER_VTABLE + VF_DEAD) = DEAD_FN;
    MEM32(VOCAL_VTABLE + 0x8u) = VOCAL_FN;
    MEM32(PLACEHOLDER) = BASE_VTABLE;
    for (int i = 4; i < 12; i++) MEM32(BASE_VTABLE + (uint32_t)i * 4u) = 0x00800000u + (uint32_t)i * 0x10u;
    MEM32(BASE_VTABLE + 44u) = LOAD_FN;
    for (int i = 0; i < 0x2E; i++) MEM32(BRAIN + ACTIVITIES + (uint32_t)i * 4u) = PLACEHOLDER;
    MEM32(BRAIN + 0x10u) = SELF;
    MEM32(HEADER + 0x8u) = HEADER;
    g_esi = BRAIN + ACTIVITIES + 0x2E * 4u;
    g_edi = 0;

    ai_activities_brain_hook();
    die = MEM32(BRAIN + ACTIVITIES + EAT_DIE * 4u);
    jump = MEM32(BRAIN + ACTIVITIES + EAT_JUMP * 4u);
    CHECK(die != PLACEHOLDER && jump != PLACEHOLDER && die != jump);
    die_vtable = MEM32(die), jump_vtable = MEM32(jump);
    CHECK(die_vtable && jump_vtable && die_vtable != jump_vtable);
    CHECK(g_install_calls == 2);
    CHECK(!strcmp((const char*)ADDR(die + 0x4Cu), "Vocal Dying"));
    CHECK(!strcmp((const char*)ADDR(jump + 0x4Cu), "Jump"));
    CHECK(MEM32(die + ACT_REQUIRED) == 0x11u && MEM32(die + ACT_USED) == 0x11u);
    CHECK(MEM32(jump + ACT_REQUIRED) == 0x8u && MEM32(jump + ACT_USED) == 0u);
    CHECK(MEM32(jump + ACT_FLAGS) == 0x200u);
    CHECK(MEMF(die + ACT_FEELINGS + 6u * 4u) == 1.0f);
    CHECK(MEMF(jump + ACT_FEELINGS) == 1.0f && MEMF(jump + ACT_FEELINGS + 8u * 4u) == 1.0f);
    CHECK(MEM32(die + ACT_MOUTH_KIND) == 6 && MEMF(die + ACT_MOUTH_MAX) == 0.35f && MEMF(die + ACT_MOUTH_SPEED) == 0.75f);
    CHECK(MEMF(die + ACT_WAIT) == 2.5f);
    CHECK(MEMF(die + ACT_CAN) >= 1.0f && MEMF(die + ACT_CAN) <= 11.0f);
    for (int slot = 0; slot < 4; slot++) CHECK(host_range(MEM32(die_vtable + (uint32_t)slot * 4u)));
    for (int slot = 0; slot < 4; slot++) CHECK(host_range(MEM32(jump_vtable + (uint32_t)slot * 4u)));
    for (int slot = 4; slot < 11; slot++) CHECK(MEM32(jump_vtable + (uint32_t)slot * 4u) == 0x00800000u + (uint32_t)slot * 0x10u);
    ai_activities_brain_hook();
    CHECK(g_install_calls == 2 && MEM32(BRAIN + ACTIVITIES + EAT_DIE * 4u) == die && MEM32(BRAIN + ACTIVITIES + EAT_JUMP * 4u) == jump);

    /* Activate: the vtable's slot 1 sets or clears the active flag. */
    fn = guest_host_code_find(MEM32(die_vtable + 4u));
    CHECK(fn != NULL);
    MEM32(STACK + 4u) = 1u;
    g_ecx = die, g_esp = STACK;
    fn();
    CHECK(MEM32(die + ACT_FLAGS) & 4u);
    MEM32(STACK + 4u) = 0u;
    g_ecx = die, g_esp = STACK;
    fn();
    CHECK(!(MEM32(die + ACT_FLAGS) & 4u));

    fn = guest_host_code_find(MEM32(jump_vtable + 44u));
    CHECK(fn != NULL);
    MEMF(FEEL) = MEMF(jump + ACT_THRESHOLD);
    MEM32(FEEL + 4u) = 4u;
    MEM32(STACK + 4u) = FEEL;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(g_eax == FEEL + 16u && g_esp == STACK + 8u && MEM32(jump + ACT_FLAGS) == 0x200u);
    MEM32(FEEL + 4u) = 0x204u;
    MEMF(FEEL + 8u) = 0.5f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEM32(jump + ACT_FLAGS) == 0x204u && MEMF(jump + ACT_CAN) == 0.5f);
    MEM32(jump + ACT_FLAGS) = 0x200u;
    MEMF(FEEL) = MEMF(FEEL + 4u) = MEMF(FEEL + 8u) = 0.0f;

    /* ActDie: a dead owner rates its dying feeling, a living one does not. */
    fn = guest_host_code_find(MEM32(die_vtable + 12u));
    CHECK(fn != NULL);
    MEM32(die + ACT_FLAGS) |= 4u;
    MEMF(die + ACT_CAN) = 0.0f;
    MEMF(FEEL + 6u * 4u) = 1.0f;
    MEM32(STACK + 4u) = RESULT;
    MEM32(STACK + 8u) = FEEL;
    MEM32(STACK + 12u) = 0u;
    g_ecx = die, g_esp = STACK;
    g_dead = 1;
    fn();
    CHECK(MEMF(RESULT) == 1.0f / 9.0f && g_eax == RESULT && g_esp == STACK + 16u);
    g_dead = 0;
    g_ecx = die, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 0.0f);

    /* ActJump: at speed, an obstacle ahead within the jump distance. */
    fn = guest_host_code_find(MEM32(jump_vtable + 12u));
    CHECK(fn != NULL);
    MEMF(jump + ACT_CAN) = 0.0f;
    MEM32(NODE + 0x8u) = NIL, MEM32(NODE + 0xCu) = NIL, MEM32(NODE + 0x4u) = HEADER;
    MEM32(HEADER + 0x8u) = NODE;
    MEM8(INFLUENCE + 0x4u) = 0;
    MEMF(INFLUENCE + INFLUENCE_TO_TARGET) = 1.0f;
    MEM32(STACK + 4u) = RESULT;
    MEM32(STACK + 8u) = FEEL;
    MEMF(AI_BLOCK + 0x31BCu) = 4.0f;
    MEMF(AI_BLOCK + 0x31C8u) = 4.0f;
    MEMF(AI_BLOCK + 0x3178u) = 2.0f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 0.0f && MEM8(BRAIN + 0x118u) == 0 && g_closest_calls == 0);
    MEM32(jump + ACT_FLAGS) |= 4u;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 1.0f && g_eax == RESULT && g_closest_calls == 1);
    CHECK(MEM8(BRAIN + 0x118u) == 1 && MEM8(BRAIN + 0x119u) == 1);
    MEM8(INFLUENCE + 0x4u) = 4u;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 0.0f && g_closest_calls == 1);
    MEM32(NODE + 0x4u) = NEXT_NODE;
    MEM32(WORLDVIEW + 0x8u) = 2;
    MEM32(NEXT_NODE + 0x4u) = HEADER;
    MEM32(NEXT_NODE + 0x8u) = NODE;
    MEM32(NEXT_NODE + 0xCu) = NIL;
    MEMF(NEXT_NODE + 0x10u + INFLUENCE_TO_TARGET) = 1.0f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 1.0f && g_closest_calls == 2);
    MEM32(NODE + 0x4u) = HEADER;
    MEM32(WORLDVIEW + 0x8u) = 1;
    MEM8(INFLUENCE + 0x4u) = 0;
    g_closest = 1.5f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 0.0f && MEM8(BRAIN + 0x119u) == 0);
    g_closest = 2.5f;
    MEMF(AI_BLOCK + 0x31BCu) = -4.0f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 0.0f);

    /* ActJump requests the brain's own jump: importance and speed through subJump. */
    fn = guest_host_code_find(MEM32(jump_vtable + 8u));
    CHECK(fn != NULL);
    MEM32(STACK + 4u) = 0x3F000000u;
    MEM32(STACK + 8u) = 0u;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEM8(BRAIN + 0x1B4u) == 0 && MEMF(jump + ACT_GIVE_UP) == 2.4f);
    MEM32(jump + ACT_FLAGS) |= 8u;
    MEMF(AI_BLOCK + 0x3178u) = 3.0f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(BRAIN + 0x1ACu) == 0.5f && MEMF(BRAIN + 0x1B0u) == 1.0f && MEM8(BRAIN + 0x1B4u) == 1);
    CHECK(MEMF(jump + ACT_CAN) == 3.5f);
    MEM8(BRAIN + 0x1B4u) = 0;
    MEMF(BRAIN + 0x1ACu) = 0.0f;
    g_dead = 1;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(BRAIN + 0x1ACu) == 0.0f && MEM8(BRAIN + 0x1B4u) == 0);
    fn = guest_host_code_find(MEM32(jump_vtable + 12u));
    MEM32(STACK + 4u) = RESULT;
    MEMF(AI_BLOCK + 0x3178u) = 4.0f;
    g_ecx = jump, g_esp = STACK;
    fn();
    CHECK(MEMF(RESULT) == 0.0f && MEM8(BRAIN + 0x118u) == 0);

    /* ActDie sets a head cock and plays the base vocal. */
    fn = guest_host_code_find(MEM32(die_vtable + 8u));
    CHECK(fn != NULL);
    MEM32(die + ACT_FLAGS) &= ~8u;
    MEM32(STACK + 4u) = 0x3F000000u;
    MEM32(STACK + 8u) = 0u;
    g_ecx = die, g_esp = STACK;
    g_vocal = 0;
    fn();
    CHECK(g_vocal == 1 && MEMF(die + ACT_HEAD_COCK) >= -0.7854f && MEMF(die + ACT_HEAD_COCK) <= 0.7854f);
    g_dead = 0;
    g_ecx = die, g_esp = STACK;
    fn();
    CHECK(g_vocal == 1);

    /* No bits, no objects. */
    MEM32(BRAIN + ACTIVITIES + EAT_DIE * 4u) = PLACEHOLDER;
    MEM32(BRAIN + ACTIVITIES + EAT_JUMP * 4u) = PLACEHOLDER;
    g_mask = 0;
    g_install_calls = 0;
    g_esi = BRAIN + ACTIVITIES + 0x2E * 4u;
    g_edi = 0;
    ai_activities_brain_hook();
    CHECK(MEM32(BRAIN + ACTIVITIES + EAT_DIE * 4u) == PLACEHOLDER && MEM32(BRAIN + ACTIVITIES + EAT_JUMP * 4u) == PLACEHOLDER);
    CHECK(g_install_calls == 0);

    g_session = 0;
    g_mask = JPT_AI_ACT_DIE | JPT_AI_ACT_JUMP;
    ai_activities_brain_hook();
    CHECK(g_install_calls == 0 && MEM32(BRAIN + ACTIVITIES + EAT_DIE * 4u) == PLACEHOLDER && MEM32(BRAIN + ACTIVITIES + EAT_JUMP * 4u) == PLACEHOLDER);

    ai_activities_summary();
    CHECK(strstr(g_log, "2 activity objects") != NULL);

    /* A second boot: the vtables are built again in its own guest memory, over the same host code. */
    {
        uint32_t again, act = MEM32(die_vtable + 8u);
        ai_activities_reset();
        MEM32(die_vtable + 8u) = 0;
        g_session = 1;
        g_esi = BRAIN + ACTIVITIES + 0x2E * 4u;
        g_edi = 0;
        ai_activities_brain_hook();
        again = MEM32(MEM32(BRAIN + ACTIVITIES + EAT_DIE * 4u));
        CHECK(again != die_vtable && MEM32(again + 8u) == act && host_range(act));
        g_session = 0;
    }

    /* What a game function called from inside another leaves in the registers stays with it (src/host/guest_regs.c). */
    {
        uint32_t r = 0;
        g_eax = 0x11u, g_ebx = 0x22u, g_ecx = 0x33u, g_edx = 0x44u, g_esi = 0x55u, g_edi = 0x66u, g_ebp = 0x77u;
        g_flag_k = 1u, g_flag_a = 2u, g_flag_b = 3u, g_flag_cf = 1u;
        CHECK(guest_call_keep(CLOBBER_FN, 0, NULL, 0, &r) && r == 0xC0DEu);
        CHECK(g_eax == 0x11u && g_ebx == 0x22u && g_ecx == 0x33u && g_edx == 0x44u && g_esi == 0x55u && g_edi == 0x66u && g_ebp == 0x77u);
        CHECK(g_flag_k == 1u && g_flag_a == 2u && g_flag_b == 3u && g_flag_cf == 1u);
    }
    printf("ai_activities_tests: %lu checks, %lu failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
