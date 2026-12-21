/* Trespasser CE's EnableAiActivityEx activities: ActJump, ActDie and the twelve extended classes, built on the brain's own
 * fields, containers and vtable slots, with the 1998 engine's commands. */
#include "guest_abi.h"
#include "guest_features.h"
#include "host_code.h"
#include "jpt_custom_level.h"
#include "jpt_level_features.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AI_SYSTEM GVA(0x0066E77C)
#define PLAYER GVA(0x0066EF64)
#define VOCAL_VTABLE GVA(0x00647F64)
#define DISTANCE_VTABLE GVA(0x00647AAC)
#define RAM_VTABLE GVA(0x00648090)
#define COMPOUND_VTABLE GVA(0x006476B8)
#define EXCLUSIVE_VTABLE GVA(0x00647684)
#define SUBBRAIN_VTABLE GVA(0x00647720)
#define ADD_OBJECTLESS GVA(0x00421000)
#define CLOSEST_POINT GVA(0x0042C460)
#define CALCULATE_FEELING GVA(0x0042CBB0)
#define RANDOM_NEXT GVA(0x005F5CE0)
#define BODY_LOCATION GVA(0x0041A720)
#define BODY_FACING GVA(0x0041A760)
#define HEAD_LOCATION GVA(0x0041A890)
#define HEAD_POINT GVA(0x0041A8D0)
#define FRUSTRATED GVA(0x00422610)
#define SET_WAY_POINT GVA(0x004226E0)
#define IGNORE_INFLUENCE GVA(0x0042C550)
#define FLEE_HINT GVA(0x0042D6E0)
#define MOVE_TO_LOCATION GVA(0x0042D7E0)
#define MOVE_IN_DIRECTION GVA(0x0042D9F0)
#define MOVE_HEAD_TO GVA(0x0042DB00)
#define OPEN_MOUTH GVA(0x0042DE30)
#define POINT_HEAD GVA(0x0042E100)
#define CROUCH GVA(0x0042E300)

#define BRAIN_WORLDVIEW 0x8u
#define BRAIN_CURRENT 0x31B8u
#define BODY_VELOCITY 0x31BCu
#define BODY_SPEED 0x31C8u
#define BRAIN_OWNER 0x11Cu
#define BRAIN_JUMP_ENABLED 0x118u
#define BRAIN_CAN_JUMP 0x119u
#define BRAIN_SUB_JUMP 0x1ACu
#define BRAIN_SUB_JUMP_SPEED 0x1B0u
#define BRAIN_SUB_JUMP_VALID 0x1B4u
#define ACTIVITIES 0x14u

#define EAT_DIE 13
#define EAT_JUMP 15
#define ACTIVITY_COUNT 0x2Eu

#define VF_DEAD 0x1FCu
#define VF_POSITION 0x20u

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
#define ACT_MOUTH_KIND 0x5Cu
#define ACT_MOUTH_MAX 0x60u
#define ACT_MOUTH_SPEED 0x6Cu
#define ACT_HEAD_COCK 0x70u
#define ACT_WAIT 0x74u
#define ACT_BYTES 0x78u
#define ACT_LOAD_SLOT 11u

#define FLAG_ACTIVE 0x4u
#define FLAG_CHOSEN_LAST 0x8u
#define FLAG_CONTINUE 0x3u
#define FLAG_EXCLUSIVE 0x200u

#define RES_HEAD 0x1u
#define RES_HINDLEGS 0x8u
#define RES_VOICE 0x10u
#define EVT_DIE 6
#define INFLUENCE_PASSABLE 4u
#define INFLUENCE_SET 0x4u
#define INFLUENCE_COUNT 0x8u
#define INFLUENCE_TO_TARGET 0x2F8u
#define PI_F 3.14159265358979323846f

#define BRAIN_SELF 0x10u
#define BRAIN_SUBBRAINS 0xCCu
#define SUBBRAIN_COUNT 4u
#define BRAIN_LAST_PATH 0xE8u
#define BRAIN_TRIUMPH 0x104u
#define BRAIN_STARTLED 0x105u
#define BRAIN_WIDTH 0x2B4u
#define BRAIN_HEAD_REACH 0x2BCu
#define BRAIN_SAMPLE_START 0x2FCu
#define BRAIN_SAMPLE_LENGTH 0x300u
#define SYSTEM_RANDOM 0x60u
#define SYSTEM_SYNTHESIZER 0x31B4u
#define SYNTHESIZER_FLEE_HINT 0x4u
#define COMPOUND_CHILDREN 0x5Cu
#define COMPOUND_COUNT 0xACu
#define COMPOUND_MAX 20u
#define INFLUENCE_LOCATION 0x2ECu
#define INFLUENCE_DISTANCE 0x304u
#define INFLUENCE_TARGET 0x33Cu
#define INFLUENCE_FLAGS 0x340u
#define INFLUENCE_FACING_AWAY 0x10u
#define INFLUENCE_LIVING 0x20u
#define INSTANCE_SCALE 0x4Cu /* CInstance::fGetScale, the only one an influence target has */
#define VF_ROTATION 0x28u
#define FLAG_PHASE_ONE 0x20u
#define RES_ALL 0x1Fu
#define HOWL_HEAD_POINT 0x78u
#define HOWL_NEXT_HEAD_POINT 0x84u
#define DISTANCE_START 0x5Cu
#define DISTANCE_FACTOR 0x60u
#define CIRCLE_NEAR 0x64u
#define CIRCLE_START 0x68u
#define CIRCLE_SPEED 0x74u
#define DASH_TARGET 0x5Cu
#define RAM_HEAD_POINT 0x68u
#define RAM_SLOTS 13u
#define RAM_HEAD_POINT_SLOT 12u
/* The angles the original code writes with 3.14159. */
#define CE_PI 3.14159f

enum {
    EAT_SHOULDER_CHARGE = 6, EAT_TAIL_SWIPE = 7, EAT_OUCH = 8, EAT_HELP = 9, EAT_HOWL = 10, EAT_MOVE_AWAY = 16, EAT_DONT_TOUCH = 17,
    EAT_WANDER = 18, EAT_STALK = 19, EAT_CIRCLE = 20, EAT_PURSUE = 24, EAT_JUMP_BACK = 25, EAT_GET_OUT = 26, EAT_DASH = 28,
    EAT_LOOK_AT = 30, EAT_TASTE = 31, EAT_SNIFF_TARGET = 32, EAT_BACK_AWAY = 35, EAT_COWER = 36
};

typedef enum {
    KIND_SHOULDER_CHARGE, KIND_CIRCLE, KIND_MOVE_AWAY, KIND_DONT_TOUCH, KIND_STALK, KIND_LOOK_AT, KIND_TASTE, KIND_BACK_AWAY,
    KIND_OUCH, KIND_HOWL, KIND_HELP, KIND_DASH, KIND_COUNT
} kind_t;

/* Where Trespasser CE's CreateActivities puts the object: next to another activity of the same container, or (outer) next
 * to that activity's container inside the container above it. */
typedef struct {
    kind_t kind;
    unsigned index;
    const char* name;
    float feel[9]; /* fear, love, anger, curiosity, hunger, thirst, fatigue, pain, solidity */
    uint32_t required, used, flags, bytes;
    float threshold;
    int vocal_type;
    float wait, max_mouth, mouth_speed;
    unsigned beside;
    int after, outer;
} extended_t;

/* In Trespasser CE's insertion order, so that each one put before the same neighbour keeps CE's order. */
static const extended_t k_extended[KIND_COUNT] = {
    {KIND_SHOULDER_CHARGE, EAT_SHOULDER_CHARGE, "Shoulder Charge", {-2.0f, -1.0f, 3.0f, 0, 0, 0, 0, -0.5f, -0.2f}, RES_ALL, RES_ALL, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_TAIL_SWIPE, 0, 0},
    {KIND_CIRCLE, EAT_CIRCLE, "Circle", {-1.0f, 0, 1.0f, 1.0f, 1.0f, 0, -2.0f, -3.0f, 0}, 0xFu, 0xFu, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_JUMP_BACK, 1, 0},
    {KIND_MOVE_AWAY, EAT_MOVE_AWAY, "MoveAway", {4.0f, 0, -2.0f, 0, -1.0f, 0, 2.0f, -1.0f, 0}, RES_HINDLEGS, RES_HINDLEGS, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_PURSUE, 0, 0},
    {KIND_DONT_TOUCH, EAT_DONT_TOUCH, "DontTouch", {0.75f, 0, 0, 0, 0, 0, 0, 0, 0.75f}, RES_ALL, RES_ALL, 0, 0x78u, 0.3f, -1, 0, 0, 0, EAT_PURSUE, 0, 0},
    {KIND_STALK, EAT_STALK, "Stalk", {-3.0f, -1.0f, 2.5f, 0, 6.0f, 0, -4.0f, -4.0f, 0}, RES_HEAD | RES_HINDLEGS, RES_HEAD | RES_HINDLEGS, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_PURSUE, 0, 0},
    {KIND_LOOK_AT, EAT_LOOK_AT, "LookAt", {0, 0, 0, 2.0f, 0, 0, 0, 0, 0}, RES_HEAD, RES_HEAD, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_SNIFF_TARGET, 0, 0},
    {KIND_TASTE, EAT_TASTE, "Taste", {0, 0, 0, 2.0f, 0, 0, 0, 0, 0}, RES_ALL, RES_ALL, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_SNIFF_TARGET, 0, 0},
    {KIND_BACK_AWAY, EAT_BACK_AWAY, "Back Away", {0, 0, 0, 2.0f, 0, 0, 0, 0, 0}, RES_ALL, RES_ALL, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_COWER, 0, 0},
    {KIND_OUCH, EAT_OUCH, "Vocal Ouch", {0, 0, 0, 0, 0, 0, 0, 5.0f, 0}, RES_HEAD | RES_VOICE, RES_ALL, FLAG_EXCLUSIVE, 0x78u, 0.0001f, 0, 0.01f, 0.85f, 1.0f, EAT_WANDER, 0, 1},
    {KIND_HOWL, EAT_HOWL, "Vocal Howl", {-3.0f, 0, 0, 1.0f, 2.0f, 0, -3.0f, 0, 0}, RES_ALL, RES_ALL, 0, 0x88u, 0.0001f, 2, 8.5f, 0.85f, 0.3f, EAT_WANDER, 0, 1},
    {KIND_HELP, EAT_HELP, "Vocal Help", {1.0f, 0, 0, 2.0f, 0, 0, 1.0f, 0, 0}, RES_HEAD | RES_VOICE, RES_HEAD | RES_VOICE, 0, 0x78u, 0.0001f, 1, 12.0f, 0.65f, 1.0f, EAT_WANDER, 0, 1},
    {KIND_DASH, EAT_DASH, "Dash", {1.5f, 0, 1.5f, 0, 1.5f, 0, 0, 4.5f, 0}, RES_HINDLEGS, RES_HINDLEGS, 0, 0x78u, 0.0001f, -1, 0, 0, 0, EAT_GET_OUT, 0, 0},
};

static struct {
    int ready, extended_ready, extended_failed;
    uint32_t base_vtable;
    uint32_t jump_vtable, die_vtable;
    uint32_t activate_va, jump_act_va, jump_rate_va, die_act_va, die_rate_va, destroy_va;
    uint32_t vocal_act, add_objectless, base_load, load_va;
    uint32_t base_rate, vocal_rate, distance_rate;
    uint32_t vtables[KIND_COUNT];
    unsigned made;
} A;

static int active(uint32_t act) { return (MEM32(act + ACT_FLAGS) & FLAG_ACTIVE) != 0; }
static float now(void) { return MEMF(MEM32(AI_SYSTEM) + 0x3178u); }
static uint32_t brain(void) {
    const uint32_t system = MEM32(AI_SYSTEM);
    return system ? MEM32(system + BRAIN_CURRENT) : 0;
}
static uint32_t owner(uint32_t b) { return b ? MEM32(b + BRAIN_OWNER) : 0; }


static int call_virtual(uint32_t self, uint32_t slot, const uint32_t* args, int count, uint32_t* result) {
    uint32_t vtable, fn;
    if (!self || !guest_read32(self, &vtable) || !guest_read32(vtable + slot, &fn) || !fn) return 0;
    return guest_call_keep(fn, self, args, count, result);
}

static int dead(uint32_t object) {
    uint32_t r = 0;
    call_virtual(object, VF_DEAD, NULL, 0, &r);
    return (r & 0xFFu) != 0;
}

static void set_active(uint32_t act, int on) {
    const uint32_t flags = MEM32(act + ACT_FLAGS);
    MEM32(act + ACT_FLAGS) = on ? (flags | FLAG_ACTIVE) : (flags & ~(uint32_t)FLAG_ACTIVE);
}

static void activate(void) {
    set_active(g_ecx, (MEM32(g_esp + 4u) & 0xFFu) != 0);
    GUEST_RETURN_STDCALL(1);
}

static void destroy(void) {
    g_eax = g_ecx;
    GUEST_RETURN_STDCALL(1);
}

static void dont_continue(uint32_t act) {
    MEM32(act + ACT_FLAGS) &= ~(uint32_t)FLAG_CONTINUE;
    MEMF(act + ACT_MULTIPLIER) = 0.0f;
    MEMF(act + ACT_NEXT_MULTIPLIER) = 0.0f;
}

static void jump_act(void) {
    const uint32_t act = g_ecx, b = brain();
    const uint32_t own = owner(b);
    if (!active(act) || !own || dead(own)) {
        GUEST_RETURN_STDCALL(2);
        return;
    }
    const float t = now(), importance = MEMF(g_esp + 4u);
    if (!(MEM32(act + ACT_FLAGS) & FLAG_CHOSEN_LAST)) MEMF(act + ACT_GIVE_UP) = t + 0.4f;
    if (MEMF(act + ACT_GIVE_UP) <= t) {
        if (importance > MEMF(b + BRAIN_SUB_JUMP)) {
            MEMF(b + BRAIN_SUB_JUMP) = importance;
            MEMF(b + BRAIN_SUB_JUMP_SPEED) = 1.0f;
            MEM8(b + BRAIN_SUB_JUMP_VALID) = 1;
        }
        MEMF(act + ACT_CAN) = t + 0.5f;
        dont_continue(act);
    }
    GUEST_RETURN_STDCALL(2);
}

static float jump_influence(uint32_t b, uint32_t own, uint32_t velocity, float speed) {
    const uint32_t buf = guest_scratch(2, 32u);
    uint32_t at = 0, nil = 0;
    uint32_t view = 0, header = 0, count = 0, it = 0, right = 0;
    if (!buf || !guest_read32(b + BRAIN_WORLDVIEW, &view) || !view || !guest_read32(view + INFLUENCE_SET, &header) || !header) return 0.0f;
    if (!guest_read32(view + INFLUENCE_COUNT, &count) || !count || !guest_read32(header + 8u, &it) || it == header ||
        !guest_read32(it + 8u, &nil) || !nil ||
        !call_virtual(own, VF_POSITION, &buf, 1, &at) || !at) return 0.0f;
    const uint32_t args[2] = {buf + 16u, at};
    const float speed_sq = speed * speed;
    const uint64_t limit = (uint64_t)count * 4u;
    uint64_t steps = 0;
    while (it != header && it != nil && steps++ < limit) {
        const uint32_t influence = it + 0x10u;
        uint32_t flags = 0;
        if (!guest_read32(influence + 4u, &flags)) return 0.0f;
        uint32_t closest = 0;
        if (!(flags & INFLUENCE_PASSABLE) && guest_call_keep(CLOSEST_POINT, influence, args, 2, &closest) && closest) {
            const float dx = MEMF(closest) - MEMF(at), dy = MEMF(closest + 4u) - MEMF(at + 4u), dz = MEMF(closest + 8u) - MEMF(at + 8u);
            const float distance = dx * dx + dy * dy + dz * dz;
            if (distance <= speed_sq * 0.5f) {
                const uint32_t target = influence + INFLUENCE_TO_TARGET;
                const float ahead = MEMF(velocity) * MEMF(target) + MEMF(velocity + 4u) * MEMF(target + 4u) + MEMF(velocity + 8u) * MEMF(target + 8u);
                if (ahead >= 0.0f) {
                    if (distance < speed_sq * 0.25f) {
                        MEM8(b + BRAIN_CAN_JUMP) = 0;
                    } else {
                        return 1.0f;
                    }
                }
            }
        }
        /* This STL uses a leaf sentinel distinct from the header. */
        if (!guest_read32(it + 0xCu, &right)) return 0.0f;
        if (right != nil) {
            it = right;
            while (steps++ < limit) {
                if (!guest_read32(it + 8u, &right)) return 0.0f;
                if (right == nil) break;
                it = right;
            }
        } else {
            uint32_t parent = 0;
            if (!guest_read32(it + 4u, &parent)) return 0.0f;
            while (parent != header && steps++ < limit) {
                if (!guest_read32(parent + 0xCu, &right)) return 0.0f;
                if (it != right) break;
                it = parent;
                if (!guest_read32(parent + 4u, &parent)) return 0.0f;
            }
            it = parent;
        }
    }
    return 0.0f;
}

static void jump_rate(void) {
    const uint32_t act = g_ecx, b = brain();
    const uint32_t result = MEM32(g_esp + 4u);
    const uint32_t own = owner(b);
    float value = 0.0f;
    const int on = active(act) && own && !dead(own);
    if (b) {
        MEM8(b + BRAIN_JUMP_ENABLED) = on;
        MEM8(b + BRAIN_CAN_JUMP) = on;
    }
    if (on && !(MEMF(act + ACT_CAN) > now())) {
        if (MEM32(act + ACT_FLAGS) & FLAG_CHOSEN_LAST) {
            value = 1.0f;
        } else {
            const uint32_t system = MEM32(AI_SYSTEM);
            const float speed = MEMF(system + BODY_SPEED);
            MEM8(b + BRAIN_CAN_JUMP) = speed > 2.0f;
            if (speed > 2.0f) value = jump_influence(b, own, system + BODY_VELOCITY, speed);
        }
    }
    if (result) MEMF(result) = value;
    g_eax = result;
    GUEST_RETURN_STDCALL(3);
}

static void die_rate(void) {
    const uint32_t act = g_ecx;
    const uint32_t result = MEM32(g_esp + 4u), feel = MEM32(g_esp + 8u), own = owner(brain());
    float value = 0.0f;
    if (active(act) && !(MEMF(act + ACT_CAN) > now()) && own && feel && dead(own)) {
        for (int i = 8; i >= 0; i--) value += MEMF(act + ACT_FEELINGS + (uint32_t)i * 4u) * MEMF(feel + (uint32_t)i * 4u);
        value = value > 0.0f ? value * (1.0f / 9.0f) : 0.0f;
        if (value > 1.0f) value = 1.0f;
        value *= MEMF(act + ACT_MULTIPLIER);
        if (value > 1.0f) value = 1.0f;
    }
    if (result) MEMF(result) = value;
    g_eax = result;
    GUEST_RETURN_STDCALL(3);
}

static void die_act(void) {
    const uint32_t act = g_ecx;
    const uint32_t args[2] = {MEM32(g_esp + 4u), MEM32(g_esp + 8u)};
    const uint32_t own = owner(brain());
    if (active(act) && own && dead(own)) {
        if (!(MEM32(act + ACT_FLAGS) & FLAG_CHOSEN_LAST))
            MEMF(act + ACT_HEAD_COCK) = ((float)rand() / (float)RAND_MAX - 0.5f) * PI_F * 0.5f;
        guest_call_keep(A.vocal_act, act, args, 2, NULL);
    }
    GUEST_RETURN_STDCALL(2);
}

static void load_activity(void) {
    const uint32_t act = g_ecx, source = MEM32(g_esp + 4u);
    const uint32_t flags = MEM32(act + ACT_FLAGS);
    const float can_act = MEMF(act + ACT_CAN), threshold = MEMF(act + ACT_THRESHOLD);
    uint32_t end = source;
    if (guest_call_keep(A.base_load, act, &source, 1, &end) &&
        (MEM32(act + ACT_FLAGS) & ~(uint32_t)FLAG_ACTIVE) == 0 && MEMF(act + ACT_THRESHOLD) == threshold &&
        MEMF(act + ACT_CAN) == 0.0f && MEMF(act + ACT_GIVE_UP) == 0.0f) {
        /* Older saves can carry the single retail placeholder's flags in both slots. */
        MEM32(act + ACT_FLAGS) = flags;
        MEMF(act + ACT_CAN) = can_act;
    }
    g_eax = end;
    GUEST_RETURN_STDCALL(1);
}

static void table(uint32_t vtable, uint32_t activate_va, uint32_t act, uint32_t rate) {
    for (int i = 4; i < 12; i++) MEM32(vtable + (uint32_t)i * 4u) = MEM32(A.base_vtable + (uint32_t)i * 4u);
    MEM32(vtable) = A.destroy_va;
    MEM32(vtable + 4u) = activate_va;
    MEM32(vtable + 8u) = act;
    MEM32(vtable + 12u) = rate;
    MEM32(vtable + 4u * ACT_LOAD_SLOT) = A.load_va;
}

static void base_fields(uint32_t act, uint32_t bytes, uint32_t vtable, const char* name) {
    memset((void*)ADDR(act), 0, bytes);
    MEM32(act) = vtable;
    MEMF(act + ACT_THRESHOLD) = 0.0001f;
    MEMF(act + ACT_MULTIPLIER) = 1.0f;
    MEMF(act + ACT_NEXT_MULTIPLIER) = 1.0f;
    MEM32(act + ACT_REQUIRED) = 0x1Fu;
    MEM32(act + ACT_USED) = 0x1Fu;
    snprintf((char*)ADDR(act + ACT_NAME), 16, "%s", name);
}

static uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static int chosen(uint32_t act) { return (MEM32(act + ACT_FLAGS) & FLAG_CHOSEN_LAST) != 0; }

static void try_continue(uint32_t act, float multiplier) {
    MEM32(act + ACT_FLAGS) |= FLAG_CONTINUE;
    MEMF(act + ACT_MULTIPLIER) = multiplier;
    MEMF(act + ACT_NEXT_MULTIPLIER) = multiplier;
}

/* The game's own CRandom of gaiSystem, so that the activities draw from the sequence Trespasser CE draws from. */
static uint32_t random_next(void) {
    const uint32_t system = MEM32(AI_SYSTEM);
    uint32_t value = 0;
    if (system) guest_call_keep(RANDOM_NEXT, system + SYSTEM_RANDOM, NULL, 0, &value);
    return value;
}

static float random_between(float lo, float hi) { return (float)(lo + (double)random_next() / 4294967295.0 * (hi - lo)); }

/* [0, 16) a command's vector, [32, 48) a rotation, [48, 64) what gaiSystem or an instance returns. */
static uint32_t scratch(void) { return guest_scratch(2, 64u); }

static int system_vector(uint32_t fn, float* out, int n) {
    const uint32_t system = MEM32(AI_SYSTEM), buf = scratch();
    uint32_t at = 0, slot_va = buf + 48u;
    for (int i = 0; i < n; i++) out[i] = 0.0f;
    if (!system || !buf || !guest_call_keep(fn, system, &slot_va, 1, &at) || !at) return 0;
    for (int i = 0; i < n; i++) out[i] = MEMF(at + (uint32_t)i * 4u);
    return 1;
}

static void instance_position(uint32_t object, float out[3]) {
    const uint32_t buf = scratch();
    uint32_t at = 0, slot_va = buf + 48u;
    out[0] = out[1] = out[2] = 0.0f;
    if (buf && call_virtual(object, VF_POSITION, &slot_va, 1, &at) && at)
        for (int i = 0; i < 3; i++) out[i] = MEMF(at + (uint32_t)i * 4u);
}

static void instance_rotation(uint32_t object, float q[4]) {
    const uint32_t buf = scratch();
    uint32_t at = 0, slot_va = buf + 32u;
    q[0] = 1.0f, q[1] = q[2] = q[3] = 0.0f;
    if (buf && call_virtual(object, VF_ROTATION, &slot_va, 1, &at) && at)
        for (int i = 0; i < 4; i++) q[i] = MEMF(at + (uint32_t)i * 4u);
}

/* CVector3 * CRotate3 of the engine, the quaternion stored as (c, x, y, z). */
static void rotate(const float q[4], const float v[3], float out[3]) {
    const float c = q[0], x = q[1], y = q[2], z = q[3], cc = c * c - 0.5f;
    const float rx = 2.0f * ((x * x + cc) * v[0] + (x * y - c * z) * v[1] + (x * z + c * y) * v[2]);
    const float ry = 2.0f * ((x * y + c * z) * v[0] + (y * y + cc) * v[1] + (y * z - c * x) * v[2]);
    const float rz = 2.0f * ((x * z - c * y) * v[0] + (y * z + c * x) * v[1] + (z * z + cc) * v[2]);
    out[0] = rx, out[1] = ry, out[2] = rz;
}

static void axis_rotation(float q[4], int axis, float angle) {
    q[0] = cosf(angle * 0.5f);
    q[1] = q[2] = q[3] = 0.0f;
    q[1 + axis] = sinf(angle * 0.5f);
}

static void vector_command(uint32_t fn, uint32_t act, uint32_t importance, const float* v, int n, float speed) {
    const uint32_t buf = scratch();
    if (!buf) return;
    for (int i = 0; i < n; i++) MEMF(buf + (uint32_t)i * 4u) = v[i];
    const uint32_t args[3] = {importance, buf, fbits(speed)};
    guest_call_keep(fn, act, args, 3, NULL);
}

static void point_head(uint32_t act, uint32_t importance, const float v[3], float speed) { vector_command(POINT_HEAD, act, importance, v, 3, speed); }
static void move_head_to(uint32_t act, uint32_t importance, const float v[3], float speed) { vector_command(MOVE_HEAD_TO, act, importance, v, 3, speed); }
static void move_to_location(uint32_t act, uint32_t importance, const float v[2], float speed) { vector_command(MOVE_TO_LOCATION, act, importance, v, 2, speed); }
static void move_in_direction(uint32_t act, uint32_t importance, const float v[2], float speed) { vector_command(MOVE_IN_DIRECTION, act, importance, v, 2, speed); }

static void open_mouth(uint32_t act, uint32_t importance, float amount, float speed) {
    const uint32_t args[3] = {importance, fbits(amount), fbits(speed)};
    guest_call_keep(OPEN_MOUTH, act, args, 3, NULL);
}

static void crouch(uint32_t act, uint32_t importance, float speed) {
    const uint32_t args[2] = {importance, fbits(speed)};
    guest_call_keep(CROUCH, act, args, 2, NULL);
}

static void flee_hint(uint32_t act, float rating, const float v[2]) {
    const uint32_t buf = scratch();
    if (!buf) return;
    MEMF(buf) = v[0], MEMF(buf + 4u) = v[1];
    const uint32_t args[2] = {fbits(rating), buf};
    guest_call_keep(FLEE_HINT, act, args, 2, NULL);
}

static int frustrated(uint32_t b) {
    uint32_t r = 0;
    return b && guest_call_keep(FRUSTRATED, b, NULL, 0, &r) && (r & 0xFFu) != 0;
}

static void set_way_point(uint32_t b) {
    if (b) guest_call_keep(SET_WAY_POINT, b, NULL, 0, NULL);
}

static void vocal_act(uint32_t act, uint32_t importance, uint32_t influence) {
    const uint32_t args[2] = {importance, influence};
    guest_call_keep(A.vocal_act, act, args, 2, NULL);
}

static float rate_with(uint32_t fn, uint32_t act, uint32_t result, uint32_t feel, uint32_t influence) {
    const uint32_t args[3] = {result, feel, influence};
    if (!fn || !result || !guest_call_keep(fn, act, args, 3, NULL)) return 0.0f;
    return MEMF(result);
}

/* CFeeling::rtDot of the activity's own rating feeling. */
static float rating_feeling(uint32_t act, uint32_t feel) {
    float value = 0.0f;
    if (!feel) return 0.0f;
    for (int i = 8; i >= 0; i--) value += MEMF(act + ACT_FEELINGS + (uint32_t)i * 4u) * MEMF(feel + (uint32_t)i * 4u);
    if (value < 0.0f) return 0.0f;
    value *= 1.0f / 9.0f;
    return value > 1.0f ? 1.0f : value;
}

static void rate_return(uint32_t result, float value) {
    if (result) MEMF(result) = value;
    g_eax = result;
    GUEST_RETURN_STDCALL(3);
}

#define RATE_ARGS const uint32_t act = g_ecx, result = MEM32(g_esp + 4u), feel = MEM32(g_esp + 8u), influence = MEM32(g_esp + 12u)
#define ACT_ARGS const uint32_t act = g_ecx, importance = MEM32(g_esp + 4u), influence = MEM32(g_esp + 8u)

/* Ouch and Help: twice as pressing while the animal is startled. */
static void startled_vocal_rate(void) {
    RATE_ARGS;
    const uint32_t b = brain();
    float value = rate_with(A.base_rate, act, result, feel, influence);
    if (b && MEM8(b + BRAIN_STARTLED)) value = value * 2.0f > 1.0f ? 1.0f : value * 2.0f;
    rate_return(result, value);
}

static void ouch_act(void) {
    ACT_ARGS;
    float q[4], v[3] = {0.0f, 1.0f, 0.0f}, out[3];
    if (!chosen(act)) MEMF(act + ACT_HEAD_COCK) = random_between(-PI_F * 0.125f, PI_F * 0.125f);
    vocal_act(act, importance, influence);
    instance_rotation(owner(brain()), q);
    rotate(q, v, out);
    axis_rotation(q, 0, CE_PI * 3.0f / 32.0f);
    rotate(q, out, v);
    axis_rotation(q, 2, CE_PI * 3.0f / 32.0f);
    rotate(q, v, out);
    point_head(act, importance, out, 0.8f);
    GUEST_RETURN_STDCALL(2);
}

static void help_act(void) {
    ACT_ARGS;
    if (!chosen(act)) MEMF(act + ACT_HEAD_COCK) = random_between(-PI_F * 0.25f, PI_F * 0.25f);
    vocal_act(act, importance, influence);
    GUEST_RETURN_STDCALL(2);
}

static void howl_rate(void) {
    RATE_ARGS;
    const uint32_t b = brain();
    float value = rate_with(A.vocal_rate, act, result, feel, influence);
    /* CRating::fVal += 0.5 in the original: not clamped. */
    if (active(act) && b && MEM8(b + BRAIN_TRIUMPH)) value += 0.5f;
    rate_return(result, value);
}

static void howl_act(void) {
    ACT_ARGS;
    const uint32_t b = brain(), player = MEM32(PLAYER);
    float body[3], at[3], q[4], facing[3], ahead[3] = {0.0f, 1.0f, 0.0f};
    if (!chosen(act)) MEMF(act + HOWL_NEXT_HEAD_POINT) = 0.0f;
    vocal_act(act, importance, influence);
    instance_position(player, at);
    instance_rotation(player, q);
    rotate(q, ahead, facing);
    system_vector(BODY_LOCATION, body, 3);
    if (!((at[0] - body[0]) * facing[0] + (at[1] - body[1]) * facing[1] > 0.0f)) {
        MEM32(act + ACT_USED) = MEM32(act + ACT_REQUIRED);
        if (MEMF(act + HOWL_NEXT_HEAD_POINT) < now()) {
            MEMF(act + HOWL_HEAD_POINT + 8u) = 1.0f;
            MEMF(act + HOWL_HEAD_POINT) = random_between(-0.1f, 0.1f);
            MEMF(act + HOWL_HEAD_POINT + 4u) = random_between(-0.1f, 0.1f);
            MEMF(act + ACT_HEAD_COCK) = random_between(-PI_F * 0.25f, PI_F * 0.25f);
            MEMF(act + HOWL_NEXT_HEAD_POINT) = now() + 0.5f;
        }
        const float head[3] = {MEMF(act + HOWL_HEAD_POINT), MEMF(act + HOWL_HEAD_POINT + 4u), MEMF(act + HOWL_HEAD_POINT + 8u)};
        point_head(act, importance, head, 0.3f);
    } else {
        MEM32(act + ACT_USED) = RES_VOICE;
    }
    if (b && now() > MEMF(b + BRAIN_SAMPLE_LENGTH) + MEMF(b + BRAIN_SAMPLE_START)) MEM8(b + BRAIN_TRIUMPH) = 0;
    GUEST_RETURN_STDCALL(2);
}

static void move_away_rate(void) {
    RATE_ARGS;
    const float value = rate_with(A.distance_rate, act, result, feel, influence);
    if (influence) {
        const float away[2] = {-MEMF(influence + INFLUENCE_TO_TARGET), -MEMF(influence + INFLUENCE_TO_TARGET + 4u)};
        flee_hint(act, value, away);
    }
    rate_return(result, value);
}

static void move_away_act(void) {
    ACT_ARGS;
    const uint32_t b = brain(), system = MEM32(AI_SYSTEM), synthesizer = system ? MEM32(system + SYSTEM_SYNTHESIZER) : 0;
    float flee[2] = {0.0f, 0.0f}, facing[2];
    if (influence && frustrated(b)) {
        const uint32_t on = 1u;
        guest_call_keep(IGNORE_INFLUENCE, influence, &on, 1, NULL);
        set_way_point(b);
    }
    if (synthesizer) flee[0] = MEMF(synthesizer + SYNTHESIZER_FLEE_HINT), flee[1] = MEMF(synthesizer + SYNTHESIZER_FLEE_HINT + 4u);
    /* Normalised as Flee does it: a zero hint stays zero instead of becoming NaN. */
    const float length = sqrtf(flee[0] * flee[0] + flee[1] * flee[1]);
    if (length > 0.0f) flee[0] /= length, flee[1] /= length;
    system_vector(BODY_FACING, facing, 2);
    flee[0] += facing[0] * 2.0f, flee[1] += facing[1] * 2.0f;
    move_in_direction(act, importance, flee, 0.5f);
    GUEST_RETURN_STDCALL(2);
}

static void dont_touch_rate(void) {
    RATE_ARGS;
    float value = 0.0f, body[3];
    if (active(act) && influence) {
        value = rating_feeling(act, feel);
        system_vector(BODY_LOCATION, body, 3);
        const float dx = body[0] - MEMF(influence + INFLUENCE_LOCATION), dy = body[1] - MEMF(influence + INFLUENCE_LOCATION + 4u),
                    dz = body[2] - MEMF(influence + INFLUENCE_LOCATION + 8u), distance = dx * dx + dy * dy + dz * dz;
        if (distance > 4.0f) value = 0.0f;
        else if (distance > 1.0f) value *= 1.0f / distance;
    }
    rate_return(result, value);
}

static void dont_touch_act(void) {
    ACT_ARGS;
    if (influence) {
        const float away[2] = {-MEMF(influence + INFLUENCE_TO_TARGET), -MEMF(influence + INFLUENCE_TO_TARGET + 4u)};
        move_in_direction(act, importance, away, 1.0f);
    }
    GUEST_RETURN_STDCALL(2);
}

static void stalk_rate(void) {
    RATE_ARGS;
    const int away = !influence || (MEM32(influence + INFLUENCE_FLAGS) & INFLUENCE_FACING_AWAY);
    rate_return(result, away ? 0.0f : rate_with(A.base_rate, act, result, feel, influence));
}

static void stalk_act(void) {
    ACT_ARGS;
    if (influence) {
        const float at[3] = {MEMF(influence + INFLUENCE_LOCATION), MEMF(influence + INFLUENCE_LOCATION + 4u), MEMF(influence + INFLUENCE_LOCATION + 8u)};
        move_head_to(act, importance, at, 0.4f);
        crouch(act, importance, 1.0f);
    }
    GUEST_RETURN_STDCALL(2);
}

static void circle_rate(void) {
    RATE_ARGS;
    const uint32_t b = brain();
    float value = 0.0f;
    if (b && influence && (MEM32(influence + INFLUENCE_FLAGS) & INFLUENCE_LIVING)) {
        const uint32_t target = MEM32(influence + INFLUENCE_TARGET);
        const float distance = MEMF(influence + INFLUENCE_DISTANCE), scale = target ? MEMF(target + INSTANCE_SCALE) : 0.0f;
        if (distance < 10.0f && distance > MEMF(b + BRAIN_HEAD_REACH) + scale) value = rate_with(A.distance_rate, act, result, feel, influence);
    }
    rate_return(result, value);
}

static void circle_act(void) {
    ACT_ARGS;
    const uint32_t b = brain();
    float body[3], direction[2], head[3] = {0.0f, 0.0f, 0.0f};
    if (!influence || !b) {
        GUEST_RETURN_STDCALL(2);
        return;
    }
    system_vector(BODY_LOCATION, body, 3);
    if (!chosen(act)) {
        MEMF(act + CIRCLE_SPEED) = 1.0f;
        MEMF(act + ACT_GIVE_UP) = now() + random_between(2.0f, 5.0f);
        for (int i = 0; i < 3; i++) MEMF(act + CIRCLE_START + (uint32_t)i * 4u) = body[i];
        MEMF(act + CIRCLE_NEAR) = random_between(MEMF(b + BRAIN_WIDTH) + 0.5f, 7.0f);
        if (random_next() & 1u) MEMF(act + CIRCLE_NEAR) = -MEMF(act + CIRCLE_NEAR);
        set_way_point(b);
    } else if (MEMF(b + BRAIN_LAST_PATH) < now() - 1.0f) {
        const float rested = now() + 5.0f;
        MEMF(act + ACT_CAN) = rested;
    }
    if (MEMF(act + ACT_GIVE_UP) < now() || frustrated(b)) dont_continue(act);
    else try_continue(act, 3.0f);
    const float radius = MEMF(act + CIRCLE_NEAR), distance = MEMF(influence + INFLUENCE_DISTANCE);
    const float tx = MEMF(influence + INFLUENCE_TO_TARGET), ty = MEMF(influence + INFLUENCE_TO_TARGET + 4u);
    if (fabsf(radius) >= distance) {
        float point[3];
        system_vector(HEAD_POINT, point, 3);
        direction[0] = head[0] = point[0], direction[1] = head[1] = point[1];
        if (distance > 7.0f) {
            dont_continue(act);
            MEMF(act + ACT_CAN) = now() + 0.5f;
        }
    } else {
        const float theta = asinf(radius / distance), c = cosf(theta), s = sinf(theta);
        direction[0] = tx * c - ty * s, direction[1] = tx * s + ty * c;
        head[0] = tx, head[1] = ty;
    }
    const float speed = MEMF(act + CIRCLE_SPEED);
    move_in_direction(act, importance, direction, speed);
    point_head(act, importance, head, speed);
    GUEST_RETURN_STDCALL(2);
}

static void dash_act(void) {
    ACT_ARGS;
    float body[3], q[4], ahead[3] = {10.0f, 0.0f, 0.0f}, target[3];
    (void)influence;
    system_vector(BODY_LOCATION, body, 3);
    if (!chosen(act)) {
        MEMF(act + ACT_GIVE_UP) = now() + random_between(1.0f, 3.0f);
        axis_rotation(q, 2, random_between(0.0f, 2.0f * CE_PI));
        rotate(q, ahead, target);
        for (int i = 0; i < 3; i++) MEMF(act + DASH_TARGET + (uint32_t)i * 4u) = target[i] + body[i];
    }
    for (int i = 0; i < 3; i++) target[i] = MEMF(act + DASH_TARGET + (uint32_t)i * 4u);
    const float dx = body[0] - target[0], dy = body[1] - target[1], dz = body[2] - target[2];
    if (now() > MEMF(act + ACT_GIVE_UP) || dx * dx + dy * dy + dz * dz < 1.0f) dont_continue(act);
    else try_continue(act, 1.3f);
    move_to_location(act, importance, target, 1.0f);
    const float toward[3] = {target[0] - body[0], target[1] - body[1], target[2] - body[2]};
    point_head(act, importance, toward, 1.0f);
    GUEST_RETURN_STDCALL(2);
}

static void look_at_act(void) {
    ACT_ARGS;
    float body[3];
    if (influence) {
        system_vector(BODY_LOCATION, body, 3);
        const float toward[3] = {MEMF(influence + INFLUENCE_LOCATION) - body[0], MEMF(influence + INFLUENCE_LOCATION + 4u) - body[1],
                                 MEMF(influence + INFLUENCE_LOCATION + 8u) - body[2]};
        point_head(act, importance, toward, 1.0f);
    }
    GUEST_RETURN_STDCALL(2);
}

static void taste_act(void) {
    ACT_ARGS;
    float head[3];
    if (!influence) {
        GUEST_RETURN_STDCALL(2);
        return;
    }
    if (!chosen(act)) MEM32(act + ACT_FLAGS) &= ~(uint32_t)FLAG_PHASE_ONE;
    if (MEMF(act + ACT_GIVE_UP) < now()) dont_continue(act);
    const float target[3] = {MEMF(influence + INFLUENCE_LOCATION), MEMF(influence + INFLUENCE_LOCATION + 4u), MEMF(influence + INFLUENCE_LOCATION + 8u)};
    system_vector(HEAD_LOCATION, head, 3);
    const float dx = target[0] - head[0], dy = target[1] - head[1], dz = target[2] - head[2];
    if ((MEM32(act + ACT_FLAGS) & FLAG_PHASE_ONE) || dx * dx + dy * dy + dz * dz < 0.1f * 0.1f) {
        if (!(MEM32(act + ACT_FLAGS) & FLAG_PHASE_ONE)) {
            MEM32(act + ACT_FLAGS) |= FLAG_PHASE_ONE;
            MEMF(act + ACT_GIVE_UP) = now() + 1.0f;
        }
        const float above[3] = {target[0], target[1], target[2] + 0.1f};
        move_head_to(act, importance, above, 0.5f);
    } else {
        move_head_to(act, importance, target, 0.3f);
        open_mouth(act, importance, 0.2f, 1.0f);
    }
    GUEST_RETURN_STDCALL(2);
}

/* Trespasser CE's CActivityBackAway::Act is empty, as the original's ("Same as JumpBack. Cut."): chosen, it holds its resources
 * and issues no command. */
static void back_away_act(void) { GUEST_RETURN_STDCALL(2); }

/* CActivityRam::SetHeadPoint of Shoulder Charge: 45 degrees off the target, to one side or the other. */
static void shoulder_head_point(void) {
    const uint32_t act = g_ecx, influence = MEM32(g_esp + 4u);
    if (influence) {
        float q[4], out[3];
        const float to[3] = {MEMF(influence + INFLUENCE_TO_TARGET), MEMF(influence + INFLUENCE_TO_TARGET + 4u), MEMF(influence + INFLUENCE_TO_TARGET + 8u)};
        const int sign = (int)(random_next() & 2u) - 1;
        axis_rotation(q, 2, (float)sign * CE_PI * 0.25f);
        rotate(q, to, out);
        for (int i = 0; i < 3; i++) MEMF(act + RAM_HEAD_POINT + (uint32_t)i * 4u) = out[i];
    }
    GUEST_RETURN_STDCALL(1);
}

static int prepare(uint32_t b) {
    const uint32_t placeholder = MEM32(b + ACTIVITIES + EAT_JUMP * 4u);
    if (A.ready) return 1;
    if (!placeholder || !guest_read32(placeholder, &A.base_vtable) || !A.base_vtable) return 0;
    A.vocal_act = MEM32(VOCAL_VTABLE + 8u);
    A.add_objectless = ADD_OBJECTLESS;
    A.base_load = MEM32(A.base_vtable + 4u * ACT_LOAD_SLOT);
    if (!A.vocal_act || !A.add_objectless || !A.base_load) return 0;
    A.jump_vtable = guest_persist(12u * 4u);
    A.die_vtable = guest_persist(12u * 4u);
    if (!A.jump_vtable || !A.die_vtable) return 0;
    A.destroy_va = guest_host_code_register(destroy);
    A.activate_va = guest_host_code_register(activate);
    A.jump_act_va = guest_host_code_register(jump_act);
    A.jump_rate_va = guest_host_code_register(jump_rate);
    A.die_act_va = guest_host_code_register(die_act);
    A.die_rate_va = guest_host_code_register(die_rate);
    A.load_va = guest_host_code_register(load_activity);
    if (!A.destroy_va || !A.activate_va || !A.jump_act_va || !A.jump_rate_va || !A.die_act_va || !A.die_rate_va || !A.load_va) return 0;
    table(A.jump_vtable, A.activate_va, A.jump_act_va, A.jump_rate_va);
    table(A.die_vtable, A.activate_va, A.die_act_va, A.die_rate_va);
    A.ready = 1;
    return 1;
}

static int prepare_extended(void) {
    static const recomp_func_t acts[KIND_COUNT] = {NULL, circle_act, move_away_act, dont_touch_act, stalk_act, look_at_act, taste_act,
                                                   back_away_act, ouch_act, howl_act, help_act, dash_act};
    static const recomp_func_t rates[KIND_COUNT] = {NULL, circle_rate, move_away_rate, dont_touch_rate, stalk_rate, NULL, NULL, NULL,
                                                    startled_vocal_rate, howl_rate, startled_vocal_rate, NULL};
    uint32_t shoulder;
    if (A.extended_ready) return 1;
    if (A.extended_failed) return 0;
    A.extended_failed = 1;
    A.base_rate = MEM32(A.base_vtable + 12u);
    A.vocal_rate = MEM32(VOCAL_VTABLE + 12u);
    A.distance_rate = MEM32(DISTANCE_VTABLE + 12u);
    if (!A.base_rate || !A.vocal_rate || !A.distance_rate || !MEM32(RAM_VTABLE + 8u) || !MEM32(RAM_VTABLE + 12u)) return 0;
    for (int k = 0; k < KIND_COUNT; k++) {
        A.vtables[k] = guest_persist((k == KIND_SHOULDER_CHARGE ? RAM_SLOTS : 12u) * 4u);
        if (!A.vtables[k]) return 0;
    }
    for (int k = 1; k < KIND_COUNT; k++) {
        const uint32_t act = guest_host_code_register(acts[k]), rate = rates[k] ? guest_host_code_register(rates[k]) : A.base_rate;
        if (!act || !rate) return 0;
        table(A.vtables[k], A.activate_va, act, rate);
    }
    /* Shoulder Charge is CActivityRam with its own SetHeadPoint, the Ram vtable's thirteenth slot. */
    shoulder = guest_host_code_register(shoulder_head_point);
    if (!shoulder) return 0;
    for (uint32_t i = 0; i < RAM_SLOTS; i++) MEM32(A.vtables[KIND_SHOULDER_CHARGE] + i * 4u) = MEM32(RAM_VTABLE + i * 4u);
    MEM32(A.vtables[KIND_SHOULDER_CHARGE]) = A.destroy_va;
    MEM32(A.vtables[KIND_SHOULDER_CHARGE] + 4u) = A.activate_va;
    MEM32(A.vtables[KIND_SHOULDER_CHARGE] + 4u * ACT_LOAD_SLOT) = A.load_va;
    MEM32(A.vtables[KIND_SHOULDER_CHARGE] + 4u * RAM_HEAD_POINT_SLOT) = shoulder;
    A.extended_failed = 0;
    A.extended_ready = 1;
    return 1;
}

static int install(uint32_t b, uint32_t object, uint32_t slot) {
    if (!guest_call_keep(A.add_objectless, b, &object, 1, NULL)) return 0;
    MEM32(b + ACTIVITIES + slot) = object;
    return 1;
}

static int installed(uint32_t b, uint32_t slot, uint32_t vtable) {
    const uint32_t object = MEM32(b + ACTIVITIES + slot);
    return object && MEM32(object) == vtable;
}

static int is_container(uint32_t object) {
    uint32_t vtable = 0;
    if (!object || !guest_read32(object, &vtable)) return 0;
    return vtable == COMPOUND_VTABLE || vtable == EXCLUSIVE_VTABLE || vtable == SUBBRAIN_VTABLE;
}

static int child_index(uint32_t container, uint32_t child) {
    const uint32_t count = MEM32(container + COMPOUND_COUNT);
    for (uint32_t i = 0; i < count && i < COMPOUND_MAX; i++)
        if (MEM32(container + COMPOUND_CHILDREN + i * 4u) == child) return (int)i;
    return -1;
}

/* The compound that holds the activity: a sub-brain or pcactSelf, or one of their own compounds. */
static uint32_t container_of(uint32_t b, uint32_t child, uint32_t* parent) {
    for (uint32_t r = 0; r <= SUBBRAIN_COUNT; r++) {
        const uint32_t root = MEM32(b + (r == SUBBRAIN_COUNT ? BRAIN_SELF : BRAIN_SUBBRAINS + r * 4u));
        if (!is_container(root)) continue;
        if (child_index(root, child) >= 0) {
            *parent = 0;
            return root;
        }
        for (uint32_t i = 0; i < MEM32(root + COMPOUND_COUNT) && i < COMPOUND_MAX; i++) {
            const uint32_t inner = MEM32(root + COMPOUND_CHILDREN + i * 4u);
            if (is_container(inner) && child_index(inner, child) >= 0) {
                *parent = root;
                return inner;
            }
        }
    }
    return 0;
}

static int place(uint32_t b, const extended_t* e, uint32_t object) {
    uint32_t parent = 0, beside = MEM32(b + ACTIVITIES + e->beside * 4u), container;
    if (!beside || MEM32(beside) == A.base_vtable) return 0;
    container = container_of(b, beside, &parent);
    if (e->outer) {
        if (!container || !parent) return 0;
        beside = container, container = parent, parent = 0;
    }
    if (!container) return 0;
    const int at = child_index(container, beside);
    const uint32_t count = MEM32(container + COMPOUND_COUNT), where = (uint32_t)at + (e->after ? 1u : 0u);
    if (at < 0 || count >= COMPOUND_MAX) return 0;
    for (uint32_t i = count; i > where; i--) MEM32(container + COMPOUND_CHILDREN + i * 4u) = MEM32(container + COMPOUND_CHILDREN + (i - 1u) * 4u);
    MEM32(container + COMPOUND_CHILDREN + where * 4u) = object;
    MEM32(container + COMPOUND_COUNT) = count + 1u;
    /* CActivityCompound::AddActivity: the union of the children's feelings decides whether the compound rates them. */
    guest_call_keep(CALCULATE_FEELING, container, NULL, 0, NULL);
    if (parent) guest_call_keep(CALCULATE_FEELING, parent, NULL, 0, NULL);
    return 1;
}

static void install_extended(uint32_t b, const extended_t* e) {
    const uint32_t vtable = A.vtables[e->kind];
    uint32_t object;
    if (installed(b, e->index * 4u, vtable)) return;
    object = guest_persist(e->bytes);
    if (!object) {
        host_log("ai", "%s: no room for its activity object; the activity stays off", e->name);
        return;
    }
    base_fields(object, e->bytes, vtable, e->name);
    for (uint32_t i = 0; i < 9u; i++) MEMF(object + ACT_FEELINGS + i * 4u) = e->feel[i];
    MEMF(object + ACT_THRESHOLD) = e->threshold;
    MEM32(object + ACT_REQUIRED) = e->required;
    MEM32(object + ACT_USED) = e->used;
    MEM32(object + ACT_FLAGS) |= e->flags;
    if (e->vocal_type >= 0) {
        MEM32(object + ACT_MOUTH_KIND) = (uint32_t)e->vocal_type;
        MEMF(object + ACT_MOUTH_MAX) = e->max_mouth;
        MEMF(object + ACT_MOUTH_SPEED) = e->mouth_speed;
        MEMF(object + ACT_WAIT) = e->wait;
        MEMF(object + ACT_CAN) = now() + random_between(0.0f, 10.0f);
    }
    if (e->kind == KIND_CIRCLE || e->kind == KIND_MOVE_AWAY) {
        MEMF(object + DISTANCE_START) = 3.0f;
        MEMF(object + DISTANCE_FACTOR) = 0.5f;
    }
    if (!place(b, e, object)) {
        host_log("ai", "%s: the brain has no place for it; the activity stays off", e->name);
        return;
    }
    MEM32(b + ACTIVITIES + e->index * 4u) = object;
    A.made++;
}

static void install_die(uint32_t b) {
    uint32_t object;
    if (installed(b, EAT_DIE * 4u, A.die_vtable)) return;
    object = guest_persist(ACT_BYTES);
    if (!object) {
        host_log("ai", "ActDie: no room for its activity object; the activity stays off");
        return;
    }
    base_fields(object, ACT_BYTES, A.die_vtable, "Vocal Dying");
    MEMF(object + ACT_FEELINGS + 6u * 4u) = 1.0f;
    MEM32(object + ACT_REQUIRED) = RES_HEAD | RES_VOICE;
    MEM32(object + ACT_USED) = RES_HEAD | RES_VOICE;
    MEM32(object + ACT_MOUTH_KIND) = EVT_DIE;
    MEMF(object + ACT_MOUTH_MAX) = 0.35f;
    MEMF(object + ACT_MOUTH_SPEED) = 0.75f;
    MEMF(object + ACT_WAIT) = 2.5f;
    MEMF(object + ACT_CAN) = now() + (float)(rand() % 1000) * 0.01f;
    if (!install(b, object, EAT_DIE * 4u)) {
        host_log("ai", "ActDie: the brain would not take its activity; it stays off");
        return;
    }
    A.made++;
}

static void install_jump(uint32_t b) {
    uint32_t object;
    if (installed(b, EAT_JUMP * 4u, A.jump_vtable)) return;
    object = guest_persist(ACT_BYTES);
    if (!object) {
        host_log("ai", "ActJump: no room for its activity object; the activity stays off");
        return;
    }
    base_fields(object, ACT_BYTES, A.jump_vtable, "Jump");
    MEMF(object + ACT_FEELINGS + 0u * 4u) = 1.0f; /* FEAR */
    MEMF(object + ACT_FEELINGS + 1u * 4u) = 1.0f; /* LOVE */
    MEMF(object + ACT_FEELINGS + 2u * 4u) = 1.0f; /* ANGER */
    MEMF(object + ACT_FEELINGS + 4u * 4u) = 1.0f; /* HUNGER */
    MEMF(object + ACT_FEELINGS + 6u * 4u) = 1.0f; /* FATIGUE */
    MEMF(object + ACT_FEELINGS + 7u * 4u) = 1.0f; /* PAIN */
    MEMF(object + ACT_FEELINGS + 8u * 4u) = 1.0f; /* SOLIDITY */
    MEM32(object + ACT_REQUIRED) = RES_HINDLEGS;
    MEM32(object + ACT_USED) = 0;
    MEM32(object + ACT_FLAGS) |= FLAG_EXCLUSIVE;
    if (!install(b, object, EAT_JUMP * 4u)) {
        host_log("ai", "ActJump: the brain would not take its activity; it stays off");
        return;
    }
    A.made++;
}

void ai_activities_brain_hook(void) {
    const unsigned long long mask = jpt_custom_level_active() ? jpt_custom_level_ai_activities() & JPT_AI_ACT_CE : 0;
    uint32_t b;
    if (g_alias_entry || g_edi != 0 || !mask) return;
    b = g_esi - (ACTIVITIES + ACTIVITY_COUNT * 4u);
    if (!prepare(b)) return;
    if (mask & JPT_AI_ACT_DIE) install_die(b);
    if (mask & JPT_AI_ACT_JUMP) install_jump(b);
    if (!(mask & ~(JPT_AI_ACT_DIE | JPT_AI_ACT_JUMP))) return;
    if (!prepare_extended()) {
        if (A.extended_failed++ == 1) host_log("ai", "EnableAiActivityEx: the game's activity classes were not found; the extended activities stay off");
        return;
    }
    for (int k = 0; k < KIND_COUNT; k++)
        if (mask & JPT_AI_ACT_BIT(k_extended[k].index)) install_extended(b, &k_extended[k]);
}

void GHOOK(0x00420E0B)(void) { ai_activities_brain_hook(); }

void ai_activities_reset(void) { memset(&A, 0, sizeof A); }

void ai_activities_summary(void) {
    if (A.made) host_log("ai", "EnableAiActivityEx: %u activity objects installed", A.made);
}
