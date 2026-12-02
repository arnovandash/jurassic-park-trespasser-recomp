/* EnableAiActivityEx's twelve extended activities over a fake guest brain: where each object goes in the brain's containers,
 * its fields and vtable, the masks one bit at a time and all together (bit 35 included), and each Rate and Act against the
 * game's commands they call. No game data. */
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

/* The game's addresses the activities use (en-116). */
#define AI_SYSTEM 0x0066E77Cu
#define PLAYER_POINTER 0x0066EF64u
#define VOCAL_VTABLE 0x00647F64u
#define DISTANCE_VTABLE 0x00647AACu
#define RAM_VTABLE 0x00648090u
#define COMPOUND_VTABLE 0x006476B8u
#define EXCLUSIVE_VTABLE 0x00647684u
#define SUBBRAIN_VTABLE 0x00647720u
#define ADD_FN 0x00421000u
#define CALCULATE_FN 0x0042CBB0u
#define RANDOM_FN 0x005F5CE0u
#define BODY_LOCATION_FN 0x0041A720u
#define BODY_FACING_FN 0x0041A760u
#define HEAD_LOCATION_FN 0x0041A890u
#define HEAD_POINT_FN 0x0041A8D0u
#define FRUSTRATED_FN 0x00422610u
#define WAY_POINT_FN 0x004226E0u
#define IGNORE_FN 0x0042C550u
#define FLEE_HINT_FN 0x0042D6E0u
#define MOVE_TO_LOCATION_FN 0x0042D7E0u
#define MOVE_IN_DIRECTION_FN 0x0042D9F0u
#define MOVE_HEAD_TO_FN 0x0042DB00u
#define OPEN_MOUTH_FN 0x0042DE30u
#define POINT_HEAD_FN 0x0042E100u
#define CROUCH_FN 0x0042E300u

/* The fake's own. */
#define AI_BLOCK 0x00680000u
#define SYNTHESIZER 0x00688000u
#define BRAIN 0x00600000u
#define PLACEHOLDER 0x00610000u
#define BASE_VTABLE 0x00611000u
#define OTHER_VTABLE 0x00612000u
#define OBJECTS 0x00614000u
#define OWNER 0x00630000u
#define OWNER_VTABLE 0x00631000u
#define PLAYER 0x00632000u
#define PLAYER_VTABLE 0x00633000u
#define INFLUENCE 0x00640000u
#define TARGET 0x00642000u
#define RESULT 0x00660000u
#define FEEL 0x00661000u
#define STACK 0x00670000u
#define SCRATCH 0x00700000u
#define PERSIST 0x00710000u
#define POSITION_FN 0x00790000u
#define ROTATION_FN 0x00791000u
#define DEAD_FN 0x00792000u
#define VOCAL_ACT_FN 0x00793000u
#define VOCAL_RATE_FN 0x00794000u
#define BASE_RATE_FN 0x00795000u
#define DISTANCE_RATE_FN 0x00796000u
#define RAM_ACT_FN 0x00797000u
#define RAM_RATE_FN 0x00798000u
#define LOAD_FN 0x00799000u

#define ACTIVITIES 0x14u
#define ACT_FEELINGS 0x4u
#define ACT_THRESHOLD 0x28u
#define ACT_MULTIPLIER 0x2Cu
#define ACT_NEXT_MULTIPLIER 0x30u
#define ACT_FLAGS 0x34u
#define ACT_REQUIRED 0x3Cu
#define ACT_USED 0x40u
#define ACT_CAN 0x44u
#define ACT_GIVE_UP 0x48u
#define ACT_NAME 0x4Cu
#define CHILDREN 0x5Cu
#define COUNT 0xACu
#define INF_LOCATION 0x2ECu
#define INF_TO_TARGET 0x2F8u
#define INF_DISTANCE 0x304u
#define INF_TARGET 0x33Cu
#define INF_FLAGS 0x340u
#define PI_F 3.14159265f

enum { SUB_MOVE, SUB_ATTACK, SUB_TEST, SUB_EMOTION, SELF, MOVE_GROUP, ATTACK_GROUP, OBJECTLESS_GROUP, CONTAINERS };

static unsigned long g_checks, g_failures;
static unsigned long long g_mask;
static int g_session = 1, g_frustrated, g_dead;
static uint32_t g_random;
static float g_rate[4]; /* base, vocal, distance, ram */
static float g_body[3], g_facing[2], g_head[3], g_head_point[3], g_player[3], g_player_rotation[4] = {1, 0, 0, 0};
static char g_log[256];
static uint32_t g_containers[CONTAINERS];

typedef struct {
    uint32_t va, self, args[3];
    int count;
    float v[3];
} call_t;
static call_t g_calls[64];
static int g_call_count;

void ai_activities_brain_hook(void);

#define CHECK(c)                                          \
    do {                                                  \
        g_checks++;                                       \
        if (!(c)) {                                       \
            g_failures++;                                 \
            printf("FAILED line %d: %s\n", __LINE__, #c); \
        }                                                 \
    } while (0)

static int close_to(float a, float b) { return fabsf(a - b) < 1e-4f; }
static float as_float(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}
static uint32_t bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

void host_log(const char* tag, const char* fmt, ...) {
    va_list ap;
    (void)tag;
    va_start(ap, fmt);
    vsnprintf(g_log, sizeof g_log, fmt, ap);
    va_end(ap);
}

int jpt_custom_level_active(void) { return g_session; }
unsigned long long jpt_custom_level_ai_activities(void) { return g_mask; }

uint32_t guest_scratch(unsigned slot, uint32_t size) { return size <= 0x1000u && slot < 4 ? SCRATCH + slot * 0x1000u : 0; }

uint32_t guest_persist(uint32_t size) {
    static uint32_t next = PERSIST;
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

static void put(uint32_t at, const float* v, int n) {
    for (int i = 0; i < n; i++) MEMF(at + (uint32_t)i * 4u) = v[i];
}

static int record(uint32_t va, uint32_t self, const uint32_t* args, int count) {
    call_t* c;
    if (g_call_count == (int)(sizeof g_calls / sizeof g_calls[0])) return 0;
    c = &g_calls[g_call_count++];
    memset(c, 0, sizeof *c);
    c->va = va, c->self = self, c->count = count;
    for (int i = 0; i < count && i < 3; i++) c->args[i] = args[i];
    if (va == POINT_HEAD_FN || va == MOVE_HEAD_TO_FN)
        for (int i = 0; i < 3; i++) c->v[i] = MEMF(args[1] + (uint32_t)i * 4u);
    if (va == MOVE_TO_LOCATION_FN || va == MOVE_IN_DIRECTION_FN || va == FLEE_HINT_FN)
        for (int i = 0; i < 2; i++) c->v[i] = MEMF(args[1] + (uint32_t)i * 4u);
    return 1;
}

static const call_t* find_call(uint32_t va) {
    for (int i = 0; i < g_call_count; i++)
        if (g_calls[i].va == va) return &g_calls[i];
    return NULL;
}

static int calls_of(uint32_t va) {
    int n = 0;
    for (int i = 0; i < g_call_count; i++) n += g_calls[i].va == va;
    return n;
}

static int calculated(uint32_t container) {
    for (int i = 0; i < g_call_count; i++)
        if (g_calls[i].va == CALCULATE_FN && g_calls[i].self == container) return 1;
    return 0;
}

int guest_call(uint32_t va, uint32_t self, const uint32_t* args, int count, int pops, uint32_t* result) {
    uint32_t r = 0;
    (void)pops;
    record(va, self, args, count);
    switch (va) {
    case RANDOM_FN:
        if (self != AI_BLOCK + 0x60u) return 0;
        r = g_random;
        break;
    case BODY_LOCATION_FN: put(args[0], g_body, 3), r = args[0]; break;
    case BODY_FACING_FN: put(args[0], g_facing, 2), r = args[0]; break;
    case HEAD_LOCATION_FN: put(args[0], g_head, 3), r = args[0]; break;
    case HEAD_POINT_FN: put(args[0], g_head_point, 3), r = args[0]; break;
    case POSITION_FN: put(args[0], self == PLAYER ? g_player : g_body, 3), r = args[0]; break;
    case ROTATION_FN:
        if (self == PLAYER) put(args[0], g_player_rotation, 4);
        else MEMF(args[0]) = 1.0f, MEMF(args[0] + 4u) = MEMF(args[0] + 8u) = MEMF(args[0] + 12u) = 0.0f;
        r = args[0];
        break;
    case DEAD_FN: r = (uint32_t)g_dead; break;
    case FRUSTRATED_FN: r = 0xABCD0000u | (uint32_t)g_frustrated; break;
    case BASE_RATE_FN: MEMF(args[0]) = g_rate[0], r = args[0]; break;
    case VOCAL_RATE_FN: MEMF(args[0]) = g_rate[1], r = args[0]; break;
    case DISTANCE_RATE_FN: MEMF(args[0]) = g_rate[2], r = args[0]; break;
    case RAM_RATE_FN: MEMF(args[0]) = g_rate[3], r = args[0]; break;
    case ADD_FN: r = args[0]; break;
    case LOAD_FN:
        MEM32(self + ACT_THRESHOLD) = MEM32(args[0]);
        MEM32(self + ACT_FLAGS) = MEM32(args[0] + 4u);
        MEM32(self + ACT_CAN) = MEM32(args[0] + 8u);
        MEM32(self + ACT_GIVE_UP) = MEM32(args[0] + 12u);
        r = args[0] + 16u;
        break;
    case CALCULATE_FN: case VOCAL_ACT_FN: case RAM_ACT_FN: case WAY_POINT_FN: case IGNORE_FN: case FLEE_HINT_FN: case MOVE_TO_LOCATION_FN:
    case MOVE_IN_DIRECTION_FN: case MOVE_HEAD_TO_FN: case OPEN_MOUTH_FN: case POINT_HEAD_FN: case CROUCH_FN:
        break;
    default:
        return 0;
    }
    if (result) *result = r;
    return 1;
}

int guest_call_virtual(uint32_t self, uint32_t slot, const uint32_t* args, int count, uint32_t* result) {
    return guest_call(MEM32(MEM32(self) + slot), self, args, count, 0, result);
}

static uint32_t g_next_object = OBJECTS;
static uint32_t object_of(uint32_t vtable) {
    const uint32_t at = g_next_object;
    g_next_object += 0x100u;
    memset((void*)ADDR(at), 0, 0x100u);
    MEM32(at) = vtable;
    return at;
}

static uint32_t activity(int index) {
    const uint32_t at = object_of(OTHER_VTABLE);
    MEM32(BRAIN + ACTIVITIES + (uint32_t)index * 4u) = at;
    return at;
}

static void add(uint32_t container, uint32_t child) {
    MEM32(container + CHILDREN + MEM32(container + COUNT) * 4u) = child;
    MEM32(container + COUNT) += 1u;
}

/* The containers of CBrain::CreateActivities in the 1998 game, with the activities the extended ones go beside. */
static void fresh_brain(void) {
    g_next_object = OBJECTS;
    memset((void*)ADDR(BRAIN), 0, 0x400u);
    for (int i = 0; i < 0x2E; i++) MEM32(BRAIN + ACTIVITIES + (uint32_t)i * 4u) = PLACEHOLDER;
    MEM32(BRAIN + 0x11Cu) = OWNER;
    MEMF(BRAIN + 0x2B4u) = 1.0f;
    MEMF(BRAIN + 0x2BCu) = 1.0f;
    for (int i = 0; i < 4; i++) MEM32(BRAIN + 0xCCu + (uint32_t)i * 4u) = g_containers[i] = object_of(SUBBRAIN_VTABLE);
    MEM32(BRAIN + 0x10u) = g_containers[SELF] = object_of(COMPOUND_VTABLE);
    g_containers[MOVE_GROUP] = object_of(EXCLUSIVE_VTABLE);
    g_containers[ATTACK_GROUP] = object_of(COMPOUND_VTABLE);
    g_containers[OBJECTLESS_GROUP] = object_of(EXCLUSIVE_VTABLE);
    add(g_containers[SUB_ATTACK], g_containers[ATTACK_GROUP]);
    add(g_containers[SUB_MOVE], g_containers[MOVE_GROUP]);
    add(g_containers[ATTACK_GROUP], activity(0));
    add(g_containers[ATTACK_GROUP], activity(4));
    add(g_containers[ATTACK_GROUP], activity(7));
    add(g_containers[ATTACK_GROUP], activity(25));
    add(g_containers[MOVE_GROUP], activity(14));
    add(g_containers[MOVE_GROUP], activity(24));
    add(g_containers[SUB_EMOTION], activity(32));
    add(g_containers[SUB_EMOTION], activity(34));
    add(g_containers[SUB_EMOTION], activity(36));
    add(g_containers[OBJECTLESS_GROUP], activity(18));
    add(g_containers[OBJECTLESS_GROUP], activity(26));
    add(g_containers[SELF], g_containers[OBJECTLESS_GROUP]);
    add(g_containers[SELF], activity(38));
    g_esi = BRAIN + ACTIVITIES + 0x2E * 4u;
    g_edi = 0;
}

static uint32_t slot_object(int index) { return MEM32(BRAIN + ACTIVITIES + (uint32_t)index * 4u); }
static uint32_t child(int container, int i) { return MEM32(g_containers[container] + CHILDREN + (uint32_t)i * 4u); }
static uint32_t count_of(int container) { return MEM32(g_containers[container] + COUNT); }

static int extended(int index) {
    const uint32_t o = slot_object(index);
    return o != PLACEHOLDER && MEM32(o) != OTHER_VTABLE;
}

static recomp_func_t slot_fn(uint32_t object, unsigned slot) { return guest_host_code_find(MEM32(MEM32(object) + slot * 4u)); }

/* Runs an activity's Act: thiscall (importance, influence), ret 8. */
static int act_of(uint32_t object, float importance, uint32_t influence) {
    recomp_func_t fn = slot_fn(object, 2);
    if (!fn) return 0;
    g_call_count = 0;
    MEM32(STACK + 4u) = bits(importance);
    MEM32(STACK + 8u) = influence;
    g_ecx = object, g_esp = STACK;
    fn();
    return g_esp == STACK + 12u;
}

/* Runs an activity's Rate: thiscall (result, feel, influence), ret 12; the rating, or -1 when the call went wrong.
 * A slot that holds the game's own Rate is called as the engine would, not as host code. */
static float rate_of(uint32_t object, uint32_t influence) {
    const uint32_t target = MEM32(MEM32(object) + 12u);
    const recomp_func_t fn = guest_host_code_find(target);
    g_call_count = 0;
    MEM32(STACK + 4u) = RESULT;
    MEM32(STACK + 8u) = FEEL;
    MEM32(STACK + 12u) = influence;
    MEMF(RESULT) = -2.0f;
    if (!fn) {
        const uint32_t args[3] = {RESULT, FEEL, influence};
        return guest_call(target, object, args, 3, 12, NULL) ? MEMF(RESULT) : -1.0f;
    }
    g_ecx = object, g_esp = STACK;
    fn();
    return g_esp == STACK + 16u && g_eax == RESULT ? MEMF(RESULT) : -1.0f;
}

static void influence(float tx, float ty, float tz, float distance, uint32_t flags) {
    memset((void*)ADDR(INFLUENCE), 0, 0x400u);
    MEMF(INFLUENCE + INF_TO_TARGET) = tx, MEMF(INFLUENCE + INF_TO_TARGET + 4u) = ty, MEMF(INFLUENCE + INF_TO_TARGET + 8u) = tz;
    MEMF(INFLUENCE + INF_LOCATION) = g_body[0] + tx, MEMF(INFLUENCE + INF_LOCATION + 4u) = g_body[1] + ty;
    MEMF(INFLUENCE + INF_LOCATION + 8u) = g_body[2] + tz;
    MEMF(INFLUENCE + INF_DISTANCE) = distance;
    MEM32(INFLUENCE + INF_TARGET) = TARGET;
    MEMF(TARGET + 0x4Cu) = 1.0f;
    MEM32(INFLUENCE + INF_FLAGS) = flags;
}

static void set_now(float t) { MEMF(AI_BLOCK + 0x3178u) = t; }

static int host_code_or_game(uint32_t object) {
    const uint32_t vtable = MEM32(object);
    return guest_host_code_find(MEM32(vtable)) && guest_host_code_find(MEM32(vtable + 4u)) &&
           (guest_host_code_find(MEM32(vtable + 8u)) || MEM32(vtable + 8u) == RAM_ACT_FN);
}

static void test_install_all(void) {
    static const struct {
        int index;
        const char* name;
        uint32_t required, used, flags;
        float threshold;
        int feeling;
        float value;
    } k_rows[] = {
        {6, "Shoulder Charge", 0x1Fu, 0x1Fu, 0, 0.0001f, 2, 3.0f}, {8, "Vocal Ouch", 0x11u, 0x1Fu, 0x200u, 0.0001f, 7, 5.0f},
        {9, "Vocal Help", 0x11u, 0x11u, 0, 0.0001f, 3, 2.0f},       {10, "Vocal Howl", 0x1Fu, 0x1Fu, 0, 0.0001f, 4, 2.0f},
        {16, "MoveAway", 0x8u, 0x8u, 0, 0.0001f, 0, 4.0f},          {17, "DontTouch", 0x1Fu, 0x1Fu, 0, 0.3f, 8, 0.75f},
        {19, "Stalk", 0x9u, 0x9u, 0, 0.0001f, 4, 6.0f},             {20, "Circle", 0xFu, 0xFu, 0, 0.0001f, 7, -3.0f},
        {28, "Dash", 0x8u, 0x8u, 0, 0.0001f, 7, 4.5f},              {30, "LookAt", 0x1u, 0x1u, 0, 0.0001f, 3, 2.0f},
        {31, "Taste", 0x1Fu, 0x1Fu, 0, 0.0001f, 3, 2.0f},           {35, "Back Away", 0x1Fu, 0x1Fu, 0, 0.0001f, 3, 2.0f},
    };
    fresh_brain();
    g_mask = JPT_AI_ACT_CE;
    g_call_count = 0;
    ai_activities_brain_hook();
    for (size_t i = 0; i < sizeof k_rows / sizeof k_rows[0]; i++) {
        const uint32_t o = slot_object(k_rows[i].index);
        CHECK(extended(k_rows[i].index));
        CHECK(!strcmp((const char*)ADDR(o + ACT_NAME), k_rows[i].name));
        CHECK(MEM32(o + ACT_REQUIRED) == k_rows[i].required && MEM32(o + ACT_USED) == k_rows[i].used);
        CHECK(MEM32(o + ACT_FLAGS) == k_rows[i].flags);
        CHECK(MEMF(o + ACT_THRESHOLD) == k_rows[i].threshold && MEMF(o + ACT_MULTIPLIER) == 1.0f);
        CHECK(MEMF(o + ACT_FEELINGS + (uint32_t)k_rows[i].feeling * 4u) == k_rows[i].value);
        CHECK(host_code_or_game(o));
    }
    CHECK(extended(13) && extended(15));
    /* The vocals: their event, mouth, wait and a first chance within 10 s. */
    CHECK(MEM32(slot_object(8) + 0x5Cu) == 0 && MEMF(slot_object(8) + 0x60u) == 0.85f && MEMF(slot_object(8) + 0x74u) == 0.01f);
    CHECK(MEM32(slot_object(9) + 0x5Cu) == 1 && MEMF(slot_object(9) + 0x60u) == 0.65f && MEMF(slot_object(9) + 0x74u) == 12.0f);
    CHECK(MEM32(slot_object(10) + 0x5Cu) == 2 && MEMF(slot_object(10) + 0x6Cu) == 0.3f && MEMF(slot_object(10) + 0x74u) == 8.5f);
    CHECK(MEMF(slot_object(8) + ACT_CAN) >= 1.0f && MEMF(slot_object(8) + ACT_CAN) <= 11.0f);
    CHECK(MEMF(slot_object(16) + 0x5Cu) == 3.0f && MEMF(slot_object(16) + 0x60u) == 0.5f);
    CHECK(MEMF(slot_object(20) + 0x5Cu) == 3.0f && MEMF(slot_object(20) + 0x60u) == 0.5f);
    /* Trespasser CE's order in each container. */
    CHECK(count_of(ATTACK_GROUP) == 6 && child(ATTACK_GROUP, 2) == slot_object(6) && child(ATTACK_GROUP, 3) == slot_object(7) &&
          child(ATTACK_GROUP, 5) == slot_object(20));
    CHECK(count_of(MOVE_GROUP) == 5 && child(MOVE_GROUP, 0) == slot_object(14) && child(MOVE_GROUP, 1) == slot_object(16) &&
          child(MOVE_GROUP, 2) == slot_object(17) && child(MOVE_GROUP, 3) == slot_object(19) && child(MOVE_GROUP, 4) == slot_object(24));
    CHECK(count_of(SUB_EMOTION) == 6 && child(SUB_EMOTION, 0) == slot_object(30) && child(SUB_EMOTION, 1) == slot_object(31) &&
          child(SUB_EMOTION, 2) == slot_object(32) && child(SUB_EMOTION, 4) == slot_object(35) && child(SUB_EMOTION, 5) == slot_object(36));
    CHECK(count_of(SELF) == 5 && child(SELF, 0) == slot_object(8) && child(SELF, 1) == slot_object(10) && child(SELF, 2) == slot_object(9) &&
          child(SELF, 3) == g_containers[OBJECTLESS_GROUP]);
    CHECK(count_of(OBJECTLESS_GROUP) == 3 && child(OBJECTLESS_GROUP, 1) == slot_object(28) && child(OBJECTLESS_GROUP, 2) == slot_object(26));
    CHECK(count_of(SUB_ATTACK) == 1 && count_of(SUB_MOVE) == 1 && count_of(SUB_TEST) == 0);
    CHECK(calculated(g_containers[ATTACK_GROUP]) && calculated(g_containers[SUB_ATTACK]) && calculated(g_containers[MOVE_GROUP]) &&
          calculated(g_containers[SUB_MOVE]) && calculated(g_containers[SUB_EMOTION]) && calculated(g_containers[SELF]) &&
          calculated(g_containers[OBJECTLESS_GROUP]));
    CHECK(calls_of(ADD_FN) == 2);
    /* Shoulder Charge keeps Ram's Act and Rate and gets its own SetHeadPoint. */
    {
        const uint32_t vtable = MEM32(slot_object(6));
        CHECK(MEM32(vtable + 8u) == RAM_ACT_FN && MEM32(vtable + 12u) == RAM_RATE_FN);
        CHECK(guest_host_code_find(MEM32(vtable + 48u)) != NULL && guest_host_code_find(MEM32(vtable + 44u)) != NULL);
        for (unsigned s = 4; s < 11; s++) CHECK(MEM32(vtable + s * 4u) == RAM_VTABLE + 0x100u + s);
    }
    for (int index = 28; index <= 35; index++) {
        if (index != 28 && index != 30 && index != 31 && index != 35) continue;
        CHECK(MEM32(MEM32(slot_object(index)) + 12u) == BASE_RATE_FN);
        for (unsigned s = 4; s < 11; s++) CHECK(MEM32(MEM32(slot_object(index)) + s * 4u) == 0x00800000u + s * 0x10u);
    }
    /* A second brain hook leaves them where they are. */
    {
        const uint32_t before = slot_object(35);
        ai_activities_brain_hook();
        CHECK(slot_object(35) == before && count_of(SUB_EMOTION) == 6 && count_of(SELF) == 5);
    }
}

static void test_masks(void) {
    static const int k_bits[] = {6, 8, 9, 10, 16, 17, 19, 20, 28, 30, 31, 35};
    for (size_t i = 0; i < sizeof k_bits / sizeof k_bits[0]; i++) {
        int others = 0;
        fresh_brain();
        g_mask = JPT_AI_ACT_BIT(k_bits[i]);
        ai_activities_brain_hook();
        CHECK(extended(k_bits[i]));
        for (size_t j = 0; j < sizeof k_bits / sizeof k_bits[0]; j++) others += j != i && extended(k_bits[j]);
        CHECK(others == 0 && slot_object(13) == PLACEHOLDER && slot_object(15) == PLACEHOLDER);
        CHECK(count_of(ATTACK_GROUP) + count_of(MOVE_GROUP) + count_of(SUB_EMOTION) + count_of(SELF) + count_of(OBJECTLESS_GROUP) == 14u);
    }
    /* 0x800000000 alone: Back Away, from the high half of the 64-bit value. */
    fresh_brain();
    g_mask = 0x800000000ull;
    ai_activities_brain_hook();
    CHECK(extended(35) && !extended(31) && !extended(3));
    /* Bits Trespasser CE does not act on, nothing at all, or no package session: no object. */
    fresh_brain();
    g_mask = JPT_AI_ACT_BIT(5) | JPT_AI_ACT_BIT(11) | JPT_AI_ACT_BIT(40);
    ai_activities_brain_hook();
    CHECK(count_of(SUB_EMOTION) == 3 && count_of(SELF) == 2 && count_of(ATTACK_GROUP) == 4);
    g_mask = 0;
    ai_activities_brain_hook();
    CHECK(count_of(SELF) == 2);
    g_session = 0;
    g_mask = JPT_AI_ACT_CE;
    ai_activities_brain_hook();
    CHECK(count_of(SELF) == 2 && slot_object(8) == PLACEHOLDER);
    g_session = 1;
    /* A brain without the activity beside which CE puts it: that one stays off, the others go in. */
    fresh_brain();
    MEM32(BRAIN + ACTIVITIES + 36u * 4u) = PLACEHOLDER;
    g_mask = JPT_AI_ACT_BACK_AWAY | JPT_AI_ACT_TASTE;
    ai_activities_brain_hook();
    CHECK(!extended(35) && extended(31) && strstr(g_log, "Back Away") != NULL);
}

static void test_vocals(void) {
    const uint32_t ouch = slot_object(8), help = slot_object(9), howl = slot_object(10);
    recomp_func_t activate = slot_fn(ouch, 1);
    const call_t* c;
    float a = 3.14159f * 3.0f / 32.0f;
    CHECK(activate != NULL);
    MEM32(STACK + 4u) = 1u;
    g_ecx = ouch, g_esp = STACK;
    activate();
    CHECK((MEM32(ouch + ACT_FLAGS) & 4u) && g_esp == STACK + 8u);

    /* Ouch and Help rate as CActivity, twice as much while startled. */
    g_rate[0] = 0.4f;
    MEM8(BRAIN + 0x105u) = 0;
    CHECK(close_to(rate_of(ouch, 0), 0.4f) && calls_of(BASE_RATE_FN) == 1);
    MEM8(BRAIN + 0x105u) = 1;
    CHECK(close_to(rate_of(ouch, 0), 0.8f) && close_to(rate_of(help, 0), 0.8f));
    g_rate[0] = 0.7f;
    CHECK(close_to(rate_of(ouch, 0), 1.0f));
    MEM8(BRAIN + 0x105u) = 0;

    /* Ouch: a head cock within pi/8, the base vocal, then the cringe off to one side and down. */
    g_random = 0xFFFFFFFFu;
    MEM32(ouch + ACT_FLAGS) = 4u;
    CHECK(act_of(ouch, 0.5f, 0));
    CHECK(close_to(MEMF(ouch + 0x70u), PI_F * 0.125f));
    c = find_call(VOCAL_ACT_FN);
    CHECK(c && c->self == ouch && as_float(c->args[0]) == 0.5f && c->args[1] == 0);
    c = find_call(POINT_HEAD_FN);
    CHECK(c && as_float(c->args[2]) == 0.8f && close_to(c->v[0], -sinf(a) * cosf(a)) && close_to(c->v[1], cosf(a) * cosf(a)) && close_to(c->v[2], sinf(a)));
    MEM32(ouch + ACT_FLAGS) = 4u | 8u;
    MEMF(ouch + 0x70u) = 0.25f;
    CHECK(act_of(ouch, 0.5f, 0) && MEMF(ouch + 0x70u) == 0.25f && calls_of(RANDOM_FN) == 0);

    /* Help: a head cock within pi/4 and the base vocal, nothing else. */
    g_random = 0;
    MEM32(help + ACT_FLAGS) = 4u;
    CHECK(act_of(help, 0.5f, 0) && close_to(MEMF(help + 0x70u), -PI_F * 0.25f) && calls_of(VOCAL_ACT_FN) == 1 && calls_of(POINT_HEAD_FN) == 0);

    /* Howl: the base vocal rating, half a point more in triumph, unclamped as in the original. */
    g_rate[1] = 0.6f;
    MEM32(howl + ACT_FLAGS) = 4u;
    MEM8(BRAIN + 0x104u) = 1;
    CHECK(close_to(rate_of(howl, 0), 1.1f) && calls_of(VOCAL_RATE_FN) == 1);
    MEM32(howl + ACT_FLAGS) = 0;
    CHECK(close_to(rate_of(howl, 0), 0.6f));
    MEM32(howl + ACT_FLAGS) = 4u;

    /* Howl with the player looking at the animal: the head up, every resource held. */
    g_body[0] = g_body[1] = g_body[2] = 0.0f;
    g_player[0] = 0.0f, g_player[1] = 10.0f, g_player[2] = 0.0f;
    g_player_rotation[0] = 0.0f, g_player_rotation[3] = 1.0f; /* turned around: facing -y */
    MEMF(BRAIN + 0x2FCu) = 0.0f, MEMF(BRAIN + 0x300u) = 100.0f;
    set_now(1.0f);
    g_random = 0x80000000u;
    MEM32(howl + ACT_USED) = 0x10u;
    CHECK(act_of(howl, 0.5f, 0));
    c = find_call(POINT_HEAD_FN);
    CHECK(MEM32(howl + ACT_USED) == 0x1Fu && c && as_float(c->args[2]) == 0.3f && close_to(c->v[2], 1.0f) && fabsf(c->v[0]) <= 0.1f);
    CHECK(close_to(MEMF(howl + 0x84u), 1.5f) && MEM8(BRAIN + 0x104u) == 1);
    /* Looking away: the voice alone, and the sample's end clears the triumph. */
    g_player_rotation[0] = 1.0f, g_player_rotation[3] = 0.0f;
    MEMF(BRAIN + 0x300u) = 0.5f;
    CHECK(act_of(howl, 0.5f, 0) && MEM32(howl + ACT_USED) == 0x10u && calls_of(POINT_HEAD_FN) == 0 && MEM8(BRAIN + 0x104u) == 0);
}

static void test_movement(void) {
    const uint32_t away = slot_object(16), touch = slot_object(17), stalk = slot_object(19), circle = slot_object(20), dash = slot_object(28);
    const call_t* c;
    set_now(10.0f);
    g_body[0] = g_body[1] = g_body[2] = 0.0f;
    influence(1.0f, 0.0f, 0.0f, 5.0f, 0x20u);

    /* Move Away: the distance rating, and the way out registered as a flee hint. */
    g_rate[2] = 0.5f;
    CHECK(close_to(rate_of(away, INFLUENCE), 0.5f) && calls_of(DISTANCE_RATE_FN) == 1);
    c = find_call(FLEE_HINT_FN);
    CHECK(c && c->self == away && as_float(c->args[0]) == 0.5f && c->v[0] == -1.0f && c->v[1] == 0.0f);
    MEM32(SYNTHESIZER + 4u) = bits(3.0f), MEM32(SYNTHESIZER + 8u) = bits(4.0f);
    g_facing[0] = 1.0f, g_facing[1] = 0.0f;
    g_frustrated = 1;
    CHECK(act_of(away, 0.7f, INFLUENCE));
    c = find_call(IGNORE_FN);
    CHECK(c && c->self == INFLUENCE && c->args[0] == 1u && calls_of(WAY_POINT_FN) == 1);
    c = find_call(MOVE_IN_DIRECTION_FN);
    CHECK(c && as_float(c->args[0]) == 0.7f && as_float(c->args[2]) == 0.5f && close_to(c->v[0], 2.6f) && close_to(c->v[1], 0.8f));
    g_frustrated = 0;
    MEM32(SYNTHESIZER + 4u) = MEM32(SYNTHESIZER + 8u) = 0;
    CHECK(act_of(away, 0.7f, INFLUENCE) && calls_of(IGNORE_FN) == 0);
    c = find_call(MOVE_IN_DIRECTION_FN);
    CHECK(c && close_to(c->v[0], 2.0f) && close_to(c->v[1], 0.0f));

    /* Don't Touch: the rating feeling, only within 2 m, falling off past 1 m; then straight away from the target. */
    MEMF(FEEL) = 1.0f, MEMF(FEEL + 32u) = 1.0f;
    MEM32(touch + ACT_FLAGS) = 4u;
    influence(0.5f, 0.0f, 0.0f, 0.5f, 0);
    CHECK(close_to(rate_of(touch, INFLUENCE), 1.5f / 9.0f));
    influence(1.5f, 0.0f, 0.0f, 1.5f, 0);
    CHECK(close_to(rate_of(touch, INFLUENCE), 1.5f / 9.0f / 2.25f));
    influence(3.0f, 0.0f, 0.0f, 3.0f, 0);
    CHECK(rate_of(touch, INFLUENCE) == 0.0f);
    influence(0.5f, 0.0f, 0.0f, 0.5f, 0);
    MEM32(touch + ACT_FLAGS) = 0;
    CHECK(rate_of(touch, INFLUENCE) == 0.0f);
    CHECK(act_of(touch, 0.4f, INFLUENCE));
    c = find_call(MOVE_IN_DIRECTION_FN);
    CHECK(c && as_float(c->args[2]) == 1.0f && c->v[0] == -0.5f && c->v[1] == 0.0f);

    /* Stalk: nothing while the target faces away; the head to it and a crouch. */
    g_rate[0] = 0.3f;
    influence(2.0f, 1.0f, 0.5f, 3.0f, 0x10u);
    CHECK(rate_of(stalk, INFLUENCE) == 0.0f && calls_of(BASE_RATE_FN) == 0);
    influence(2.0f, 1.0f, 0.5f, 3.0f, 0);
    CHECK(close_to(rate_of(stalk, INFLUENCE), 0.3f));
    CHECK(act_of(stalk, 0.6f, INFLUENCE));
    c = find_call(MOVE_HEAD_TO_FN);
    CHECK(c && as_float(c->args[2]) == 0.4f && c->v[0] == 2.0f && c->v[1] == 1.0f && c->v[2] == 0.5f);
    c = find_call(CROUCH_FN);
    CHECK(c && c->count == 2 && as_float(c->args[0]) == 0.6f && as_float(c->args[1]) == 1.0f);

    /* Circle rates a living target between its reach and 10 m. */
    g_rate[2] = 0.45f;
    influence(5.0f, 0.0f, 0.0f, 5.0f, 0);
    CHECK(rate_of(circle, INFLUENCE) == 0.0f);
    influence(5.0f, 0.0f, 0.0f, 5.0f, 0x20u);
    CHECK(close_to(rate_of(circle, INFLUENCE), 0.45f));
    influence(12.0f, 0.0f, 0.0f, 12.0f, 0x20u);
    CHECK(rate_of(circle, INFLUENCE) == 0.0f);
    influence(1.5f, 0.0f, 0.0f, 1.5f, 0x20u);
    CHECK(rate_of(circle, INFLUENCE) == 0.0f);
    /* First time: speed, give-up time, a side distance, a fresh way point; then around the target. */
    influence(5.0f, 0.0f, 0.0f, 5.0f, 0x20u);
    {
        const float u = (float)(0x80000000u / 4294967295.0), radius = 1.5f + (7.0f - 1.5f) * u, theta = asinf(radius / 5.0f);
        g_random = 0x80000000u;
        MEM32(circle + ACT_FLAGS) = 4u;
        CHECK(act_of(circle, 0.5f, INFLUENCE));
        CHECK(MEMF(circle + 0x74u) == 1.0f && close_to(MEMF(circle + ACT_GIVE_UP), 10.0f + 2.0f + 3.0f * u) && close_to(MEMF(circle + 0x64u), radius));
        CHECK(calls_of(WAY_POINT_FN) == 1 && (MEM32(circle + ACT_FLAGS) & 3u) == 3u && MEMF(circle + ACT_MULTIPLIER) == 3.0f);
        c = find_call(MOVE_IN_DIRECTION_FN);
        CHECK(c && close_to(c->v[0], 5.0f * cosf(theta)) && close_to(c->v[1], 5.0f * sinf(theta)) && as_float(c->args[2]) == 1.0f);
        c = find_call(POINT_HEAD_FN);
        CHECK(c && c->v[0] == 5.0f && c->v[1] == 0.0f && c->v[2] == 0.0f);
    }
    /* Chosen again with no path for a second: it waits 5 s; frustrated, it stops. */
    MEM32(circle + ACT_FLAGS) = 4u | 8u;
    MEMF(BRAIN + 0xE8u) = 8.0f;
    g_frustrated = 1;
    CHECK(act_of(circle, 0.5f, INFLUENCE) && MEMF(circle + ACT_CAN) == 15.0f && (MEM32(circle + ACT_FLAGS) & 3u) == 0 &&
          MEMF(circle + ACT_MULTIPLIER) == 0.0f && calls_of(WAY_POINT_FN) == 0);
    g_frustrated = 0;
    /* Inside its own circle and far: the way the head points, and it gives up for half a second. */
    MEMF(circle + 0x64u) = -9.0f;
    influence(8.0f, 0.0f, 0.0f, 8.0f, 0x20u);
    g_head_point[0] = 0.0f, g_head_point[1] = 2.0f, g_head_point[2] = 0.0f;
    CHECK(act_of(circle, 0.5f, INFLUENCE) && MEMF(circle + ACT_CAN) == 10.5f && (MEM32(circle + ACT_FLAGS) & 3u) == 0);
    c = find_call(MOVE_IN_DIRECTION_FN);
    CHECK(c && c->v[0] == 0.0f && c->v[1] == 2.0f);

    /* Dash: 10 m in a random direction, given 1 to 3 s. */
    g_random = 0x80000000u;
    MEM32(dash + ACT_FLAGS) = 4u;
    g_body[0] = 1.0f, g_body[1] = 2.0f, g_body[2] = 3.0f;
    CHECK(act_of(dash, 0.9f, 0));
    {
        const float u = (float)(0x80000000u / 4294967295.0), angle = 2.0f * 3.14159f * u;
        CHECK(close_to(MEMF(dash + ACT_GIVE_UP), 10.0f + 1.0f + 2.0f * u));
        CHECK(close_to(MEMF(dash + 0x5Cu), 1.0f + 10.0f * cosf(angle)) && close_to(MEMF(dash + 0x60u), 2.0f + 10.0f * sinf(angle)) && MEMF(dash + 0x64u) == 3.0f);
    }
    CHECK(MEMF(dash + ACT_MULTIPLIER) == 1.3f && (MEM32(dash + ACT_FLAGS) & 3u) == 3u);
    c = find_call(MOVE_TO_LOCATION_FN);
    CHECK(c && as_float(c->args[0]) == 0.9f && c->v[0] == MEMF(dash + 0x5Cu) && c->v[1] == MEMF(dash + 0x60u) && as_float(c->args[2]) == 1.0f);
    c = find_call(POINT_HEAD_FN);
    CHECK(c && close_to(c->v[0], MEMF(dash + 0x5Cu) - 1.0f) && c->v[2] == 0.0f);
    /* There: it stops. */
    MEM32(dash + ACT_FLAGS) = 4u | 8u;
    g_body[0] = MEMF(dash + 0x5Cu), g_body[1] = MEMF(dash + 0x60u);
    CHECK(act_of(dash, 0.9f, 0) && (MEM32(dash + ACT_FLAGS) & 3u) == 0 && calls_of(RANDOM_FN) == 0);
}

static void test_head_and_attack(void) {
    const uint32_t look = slot_object(30), taste = slot_object(31), back = slot_object(35), shoulder = slot_object(6);
    recomp_func_t fn;
    const call_t* c;
    set_now(20.0f);
    g_body[0] = 1.0f, g_body[1] = 1.0f, g_body[2] = 0.0f;
    influence(2.0f, 0.0f, 1.0f, 2.0f, 0);

    /* Look At: the head toward the target. */
    CHECK(act_of(look, 0.5f, INFLUENCE));
    c = find_call(POINT_HEAD_FN);
    CHECK(c && c->v[0] == 2.0f && c->v[1] == 0.0f && c->v[2] == 1.0f && as_float(c->args[2]) == 1.0f);

    /* Taste: the head to the target with the mouth open, then up 10 cm for a second. */
    g_head[0] = 0.0f, g_head[1] = 0.0f, g_head[2] = 0.0f;
    MEM32(taste + ACT_FLAGS) = 4u | 0x20u;
    MEMF(taste + ACT_GIVE_UP) = 25.0f;
    CHECK(act_of(taste, 0.5f, INFLUENCE) && !(MEM32(taste + ACT_FLAGS) & 0x20u));
    c = find_call(MOVE_HEAD_TO_FN);
    CHECK(c && c->v[0] == 3.0f && c->v[2] == 1.0f && as_float(c->args[2]) == 0.3f);
    c = find_call(OPEN_MOUTH_FN);
    CHECK(c && as_float(c->args[1]) == 0.2f && as_float(c->args[2]) == 1.0f);
    MEM32(taste + ACT_FLAGS) |= 8u;
    g_head[0] = 3.0f, g_head[1] = 1.0f, g_head[2] = 1.05f;
    CHECK(act_of(taste, 0.5f, INFLUENCE) && (MEM32(taste + ACT_FLAGS) & 0x20u) && MEMF(taste + ACT_GIVE_UP) == 21.0f);
    c = find_call(MOVE_HEAD_TO_FN);
    CHECK(c && close_to(c->v[2], 1.1f) && as_float(c->args[2]) == 0.5f && calls_of(OPEN_MOUTH_FN) == 0);
    set_now(22.0f);
    MEM32(taste + ACT_FLAGS) |= 3u;
    CHECK(act_of(taste, 0.5f, INFLUENCE) && (MEM32(taste + ACT_FLAGS) & 3u) == 0);

    /* Back Away: Trespasser CE's Act is empty; it rates as any activity and issues nothing. */
    g_rate[0] = 0.2f;
    CHECK(close_to(rate_of(back, INFLUENCE), 0.2f));
    CHECK(act_of(back, 0.5f, INFLUENCE) && g_call_count == 0);

    /* Shoulder Charge: Ram's head point turned 45 degrees to a random side. */
    fn = guest_host_code_find(MEM32(MEM32(shoulder) + 48u));
    CHECK(fn != NULL);
    influence(1.0f, 0.0f, 0.5f, 1.0f, 0);
    g_random = 2u;
    MEM32(STACK + 4u) = INFLUENCE;
    g_ecx = shoulder, g_esp = STACK;
    fn();
    CHECK(g_esp == STACK + 8u && close_to(MEMF(shoulder + 0x68u), 0.70711f) && close_to(MEMF(shoulder + 0x6Cu), 0.70711f) && close_to(MEMF(shoulder + 0x70u), 0.5f));
    g_random = 0u;
    g_ecx = shoulder, g_esp = STACK;
    fn();
    CHECK(close_to(MEMF(shoulder + 0x68u), 0.70711f) && close_to(MEMF(shoulder + 0x6Cu), -0.70711f));

    /* Saves: the base pcLoad of every slot, keeping the object's own flags when an old save holds the placeholder's. */
    fn = guest_host_code_find(MEM32(MEM32(back) + 44u));
    CHECK(fn != NULL);
    MEM32(back + ACT_FLAGS) = 4u;
    MEMF(FEEL) = MEMF(back + ACT_THRESHOLD);
    MEM32(FEEL + 4u) = 0u, MEM32(FEEL + 8u) = 0u, MEM32(FEEL + 12u) = 0u;
    MEM32(STACK + 4u) = FEEL;
    g_ecx = back, g_esp = STACK;
    fn();
    CHECK(g_eax == FEEL + 16u && MEM32(back + ACT_FLAGS) == 4u);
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
    MEM32(AI_SYSTEM) = AI_BLOCK;
    MEM32(PLAYER_POINTER) = PLAYER;
    set_now(1.0f);
    MEM32(AI_BLOCK + 0x31B8u) = BRAIN;
    MEM32(AI_BLOCK + 0x31B4u) = SYNTHESIZER;
    MEM32(OWNER) = OWNER_VTABLE;
    MEM32(OWNER_VTABLE + 0x20u) = POSITION_FN;
    MEM32(OWNER_VTABLE + 0x28u) = ROTATION_FN;
    MEM32(OWNER_VTABLE + 0x1FCu) = DEAD_FN;
    MEM32(PLAYER) = PLAYER_VTABLE;
    MEM32(PLAYER_VTABLE + 0x20u) = POSITION_FN;
    MEM32(PLAYER_VTABLE + 0x28u) = ROTATION_FN;
    MEM32(VOCAL_VTABLE + 8u) = VOCAL_ACT_FN;
    MEM32(VOCAL_VTABLE + 12u) = VOCAL_RATE_FN;
    MEM32(DISTANCE_VTABLE + 12u) = DISTANCE_RATE_FN;
    for (unsigned s = 0; s < 13; s++) MEM32(RAM_VTABLE + s * 4u) = RAM_VTABLE + 0x100u + s;
    MEM32(RAM_VTABLE + 8u) = RAM_ACT_FN;
    MEM32(RAM_VTABLE + 12u) = RAM_RATE_FN;
    MEM32(PLACEHOLDER) = BASE_VTABLE;
    for (unsigned s = 4; s < 12; s++) MEM32(BASE_VTABLE + s * 4u) = 0x00800000u + s * 0x10u;
    MEM32(BASE_VTABLE + 12u) = BASE_RATE_FN;
    MEM32(BASE_VTABLE + 44u) = LOAD_FN;
    MEM32(RAM_VTABLE + 44u) = LOAD_FN;

    test_install_all();
    test_vocals();
    test_movement();
    test_head_and_attack();
    test_masks();
    ai_activities_summary();
    CHECK(strstr(g_log, "activity objects installed") != NULL);
    printf("ai_extended_activities_tests: %lu checks, %lu failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
