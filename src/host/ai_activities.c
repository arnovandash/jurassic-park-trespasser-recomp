/* ActJump and ActDie: the two extended AI activities, with the brain's own fields and vtable slots. */
#include "guest_abi.h"
#include "guest_features.h"
#include "host_code.h"
#include "jpt_custom_level.h"
#include "jpt_level_features.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AI_SYSTEM GVA(0x0066E77C)
#define VOCAL_VTABLE GVA(0x00647F64)
#define ADD_OBJECTLESS GVA(0x00421000)
#define CLOSEST_POINT GVA(0x0042C460)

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

static struct {
    int ready;
    uint32_t base_vtable;
    uint32_t jump_vtable, die_vtable;
    uint32_t activate_va, jump_act_va, jump_rate_va, die_act_va, die_rate_va, destroy_va;
    uint32_t vocal_act, add_objectless, base_load, load_va;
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

static void base_fields(uint32_t act, uint32_t vtable, const char* name) {
    memset((void*)ADDR(act), 0, ACT_BYTES);
    MEM32(act) = vtable;
    MEMF(act + ACT_THRESHOLD) = 0.0001f;
    MEMF(act + ACT_MULTIPLIER) = 1.0f;
    MEMF(act + ACT_NEXT_MULTIPLIER) = 1.0f;
    MEM32(act + ACT_REQUIRED) = 0x1Fu;
    MEM32(act + ACT_USED) = 0x1Fu;
    snprintf((char*)ADDR(act + ACT_NAME), 16, "%s", name);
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

static int install(uint32_t b, uint32_t object, uint32_t slot) {
    if (!guest_call_keep(A.add_objectless, b, &object, 1, NULL)) return 0;
    MEM32(b + ACTIVITIES + slot) = object;
    return 1;
}

static int installed(uint32_t b, uint32_t slot, uint32_t vtable) {
    const uint32_t object = MEM32(b + ACTIVITIES + slot);
    return object && MEM32(object) == vtable;
}

void ai_activities_brain_hook(void) {
    const unsigned mask = jpt_custom_level_active() ? jpt_custom_level_ai_activities() : 0;
    const int want_die = (mask & JPT_AI_ACT_DIE) != 0, want_jump = (mask & JPT_AI_ACT_JUMP) != 0;
    uint32_t b, object;
    if (g_alias_entry || g_edi != 0 || (!want_die && !want_jump)) return;
    b = g_esi - (ACTIVITIES + ACTIVITY_COUNT * 4u);
    if (!prepare(b)) return;
    if (want_die && !installed(b, EAT_DIE * 4u, A.die_vtable)) {
        object = guest_persist(ACT_BYTES);
        if (!object) {
            host_log("ai", "ActDie: no room for its activity object; the activity stays off");
            return;
        }
        base_fields(object, A.die_vtable, "Vocal Dying");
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
    if (want_jump && !installed(b, EAT_JUMP * 4u, A.jump_vtable)) {
        object = guest_persist(ACT_BYTES);
        if (!object) {
            host_log("ai", "ActJump: no room for its activity object; the activity stays off");
            return;
        }
        base_fields(object, A.jump_vtable, "Jump");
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
}

void GHOOK(0x00420E0B)(void) { ai_activities_brain_hook(); }

void ai_activities_summary(void) {
    if (A.made) host_log("ai", "ActJump and ActDie: %u activity objects installed", A.made);
}
