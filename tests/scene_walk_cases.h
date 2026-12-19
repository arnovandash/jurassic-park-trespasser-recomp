/* Random partition trees walked by the lifted renderer walk (0x00519B20) and by src/host/scene_walk.c, included by
 * water_tests.c: the same calls with the same arguments, the same memory and registers left. */

#include "scene_walk.h"

void lifted_sub_00519B20(void);
void sub_0044CB60(void);
void sub_0046A140(void);
void sub_00477A40(void);
void sub_0048AFE0(void);
void sub_0048B040(void);
void sub_0049F540(void);
void sub_004A3820(void);
void sub_004A38D0(void);
void sub_004A3A30(void);
void sub_004A3E20(void);
void sub_00485390(void);
void sub_004A7310(void);
void sub_004D24E0(void);
void sub_00614AB0(void);
void sub_00614C00(void);
void sub_00614D90(void);
void sub_006154C0(void);
void sub_00631610(void);

#define WALK_INSTANCE 0x0064B22Cu
#define WALK_SPACE 0x0064CAECu
#define WALK_QUERY 0x0064CC54u
#define WALK_MESH 0x0064C540u
#define WALK_NULL 0x00669B90u
#define WALK_FAKE 0x7E000200u
#define WALK_STACK_SAFE (STACK_TOP - 0x8000u)
#define WALK_PARTS 96u

enum { WALK_MOVING = 0x00, WALK_VISIT = 0x10, WALK_LOD_SIZE = 0x20, WALK_PRERENDER = 0x30, WALK_RENDER = 0x40, WALK_RELEASE = 0x50,
       WALK_SIDE = 0x60 };

static struct {
    int kernel, small_null;
    uint32_t renderer, context, inverse, root, entity, parts, occluders, count, side;
    unsigned long unexpected, renders, differences;
} g_walk;

int continuous_active(void) { return 0; }

int guest_call_virtual(uint32_t self, uint32_t slot, const uint32_t* args, int count, uint32_t* result) {
    recomp_func_t fn = recomp_lookup(get32(get32(self) + slot));
    if (!fn) return 0;
    for (int i = count - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, RECOMP_RETADDR);
    g_ecx = self;
    fn();
    if (result) *result = g_eax;
    return 1;
}

void sub_00519B20(void) {
    if (g_walk.kernel) scene_walk();
    else lifted_sub_00519B20();
}

static void walk_after_tests(void) {
    g_alias_entry = 0x0051A322u;
    sub_00519B20();
}

static uint32_t walk_hash(uint32_t v) { return (v * 2654435761u) >> 13; }

static void walk_return(uint32_t eax, uint32_t pops) {
    g_eax = eax, g_ecx = 0xC0C0C0C0u, g_edx = 0xD0D0D0D0u;
    g_esp += 4u + pops;
}

static void walk_log(uint32_t kind, uint32_t args) {
    log32(kind), log32(g_esp), log32(g_cur_func);
    for (uint32_t i = 0; i < args; i++) log32(get32(g_esp + 4 + 4 * i));
}

static void walk_log_bytes(uint32_t va, uint32_t words) {
    for (uint32_t i = 0; i < words; i++) log32(get32(va + 4 * i));
}

static void walk_moving(void) { walk_return(walk_hash(g_ecx) & 1u, 0); }

static void walk_visit(void) {
    walk_log(0x5701u, 1);
    walk_return(1, 4);
}

static void walk_lod_size(void) {
    walk_log(0x5702u, 2);
    RECOMP_X87_PUSH(3.25);
    walk_return(1, 8);
}

static void walk_prerender(void) {
    walk_log(0x5703u, 1);
    log32(g_ecx);
    walk_return(1, 4);
}

static void walk_render(void) {
    const uint32_t presence = get32(g_esp + 12), transform = get32(g_esp + 16), set = get32(g_esp + 20);
    g_walk.renders++;
    walk_log(0x5704u, 6);
    log32(g_ecx);
    walk_log_bytes(presence + 4, 19);
    walk_log_bytes(get32(presence + 0x44), 8);
    walk_log_bytes(transform, 12);
    walk_log_bytes(get32(set + 4), get32(set));
    walk_return(1, 24);
}

static void walk_release(void) {
    log32(0x5705u), log32(g_ecx);
    walk_return(1, 0);
}

static void walk_side(void) {
    uint32_t h = 0;
    for (uint32_t i = 0; i < 12; i++) h = h * 31u + get32(get32(g_esp + 4) + 4 * i);
    walk_return(1u + walk_hash(h) % 3u, 4);
}

/* bShouldCache, cdecl. */
void sub_00543830(void) {
    walk_log(0x5706u, 5);
    walk_return(walk_hash(get32(g_esp + 4)) % 7u == 0, 0);
}

/* CRenderShape level for a distance: the shape itself, with the reference the caller releases. */
void sub_004A7F10(void) {
    const uint32_t out = get32(g_esp + 4), shape = g_ecx;
    walk_log(0x5707u, 2);
    put32(out, shape);
    put32(shape + 4, get32(shape + 4) + 1u);
    walk_return(out, 8);
}

/* The scheduler's allocation: none. */
void sub_005F9DC0(void) { walk_return(0, 0); }

#define WALK_UNREACHED(name) void name(void) { g_walk.unexpected++; }
WALK_UNREACHED(sub_0041E1D0)
WALK_UNREACHED(sub_004232D0)
WALK_UNREACHED(sub_00423C80)
WALK_UNREACHED(sub_004749E0)
WALK_UNREACHED(sub_00483E70)
WALK_UNREACHED(sub_004A7F90)
WALK_UNREACHED(sub_004CCCE0)
WALK_UNREACHED(sub_004CE3C0)
WALK_UNREACHED(sub_005479B0)

static recomp_func_t walk_lookup(uint32_t va) {
    switch (va) {
    case WALK_FAKE + WALK_MOVING: return walk_moving;
    case WALK_FAKE + WALK_VISIT: return walk_visit;
    case WALK_FAKE + WALK_LOD_SIZE: return walk_lod_size;
    case WALK_FAKE + WALK_PRERENDER: return walk_prerender;
    case WALK_FAKE + WALK_RENDER: return walk_render;
    case WALK_FAKE + WALK_RELEASE: return walk_release;
    case WALK_FAKE + WALK_SIDE: return walk_side;
    case 0x0046A140u: return sub_0046A140;
    case 0x0048AFE0u: return sub_0048AFE0;
    case 0x0048B040u: return sub_0048B040;
    case 0x0049F540u: return sub_0049F540;
    case 0x004A3820u: return sub_004A3820;
    case 0x004A38D0u: return sub_004A38D0;
    case 0x004A3A30u: return sub_004A3A30;
    case 0x004A3E20u: return sub_004A3E20;
    case 0x00485390u: return sub_00485390;
    case 0x004A7310u: return sub_004A7310;
    case 0x004D24E0u: return sub_004D24E0;
    case 0x0051A322u: return walk_after_tests;
    case 0x00614AB0u: return sub_00614AB0;
    case 0x00614C00u: return sub_00614C00;
    case 0x00614D90u: return sub_00614D90;
    case 0x006154C0u: return sub_006154C0;
    case 0x00631610u: return sub_00631610;
    }
    return NULL;
}

static float walk_float(float lo, float hi) {
    static const uint32_t special[] = { 0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x00000001u };
    return rnd_below(40) ? rnd_range(lo, hi) : as_float(special[rnd_below(5)]);
}

static void walk_partition_table(uint32_t table, const uint32_t slots[5]) {
    put32(table + 0x10, slots[0]), put32(table + 0x30, slots[1]), put32(table + 0x88, slots[2]);
    put32(table + 0xF8, slots[3]), put32(table + 0x100, slots[4]);
    put32(table + 0x80, WALK_FAKE + WALK_VISIT);
    put32(table + 0x110, WALK_FAKE + WALK_PRERENDER);
    put32(table + 0x114, WALK_FAKE + WALK_LOD_SIZE);
}

static void walk_box(uint32_t at, uint32_t table) {
    put32(at, table);
    for (uint32_t k = 4; k <= 12; k += 4) putf(at + k, walk_float(0.1f, 6.0f));
}

/* A convex volume whose planes mostly face the same way from a point near the scene, so that every side comes up. */
static uint32_t walk_volume(uint32_t planes, uint32_t polyhedron, uint32_t other, float reach) {
    const uint32_t volume = alloc(0x20), table = alloc(16 * planes + 16);
    put32(volume, rnd_below(8) ? polyhedron : other);
    put32(volume + 0x14, planes), put32(volume + 0x18, table);
    for (uint32_t p = 0; p < planes; p++) {
        for (uint32_t k = 0; k < 3; k++) putf(table + 16 * p + 4 * k, walk_float(-1.0f, 1.0f));
        putf(table + 16 * p + 12, walk_float(-reach, 4.0f));
    }
    return volume;
}

static uint32_t walk_tree(uint32_t depth, uint32_t* left, uint32_t box) {
    const uint32_t p = alloc(0x90), kind = rnd_below(12);
    uint32_t last = 0, flags = (rnd_below(16) ? 0x10u : 0) | (rnd_below(16) & 15u) | 0x20u;
    if (*left) --*left;
    flags |= (rnd_below(2) ? 0x100u : 0) | (rnd_below(2) ? 0x2000u : 0) | (rnd_below(8) ? 0 : 0x4000u);
    put32(p + 0x10, flags);
    put32(p + 4, rnd()), put32(p + 8, rnd());
    *(uint16_t*)G(p + 6) = (uint16_t)(0x4100u + rnd_below(0x700)); /* squared metres, the float's high half */
    *(uint16_t*)G(p + 8) = (uint16_t)(0x4100u + rnd_below(0x700));
    put32(p + 0x18, alloc(0x100));
    if (kind < 4) {
        put32(p, kind ? WALK_SPACE : WALK_QUERY);
        for (uint32_t k = 0; k < 3; k++) putf(p + 0x28 + 4 * k, walk_float(-30.0f, 30.0f));
        walk_box(p + 0x34, box);
        for (uint32_t k = 0; k < 8 && !kind; k++) putf(p + 0x48 + 4 * k, walk_float(-1.0f, 1.0f));
    } else {
        const uint32_t info = alloc(0x10), mesh = alloc(0x80);
        put32(p, kind == 11 ? g_walk.entity : WALK_INSTANCE);
        put32(p + 0x28, info);
        for (uint32_t k = 0; k < 3; k++) putf(p + 0x30 + 4 * k, walk_float(-30.0f, 30.0f));
        for (uint32_t k = 3; k < 8; k++) putf(p + 0x30 + 4 * k, walk_float(-1.0f, 1.0f));
        if (rnd_below(3) == 0) putf(p + 0x3C, 1.0f);
        if (rnd_below(2)) putf(p + 0x4C, 1.0f);
        put32(mesh, WALK_MESH), put32(mesh + 4, 1 + rnd_below(9));
        walk_box(mesh + 0x50, box);
        put32(info + 8, kind == 10 && !depth && !g_walk.small_null ? WALK_NULL : mesh);
    }
    for (uint32_t n = depth ? rnd_below(6) : 0; n && *left; n--) {
        const uint32_t child = walk_tree(depth - 1, left, box);
        if (last) put32(last + 0x1C, child);
        else put32(p + 0x20, child);
        last = child;
    }
    return p;
}

static uint32_t walk_settings(int plain) {
    const uint32_t s = alloc(0x50);
    memset(G(s), 0, 0x50);
    put32(s + 0x28, plain || rnd_below(4) ? 0 : rnd_below(4));
    put32(s + 0x2C, plain || rnd_below(4) ? 0 : rnd_below(4));
    static const uint32_t on[] = { 0x30, 0x31, 0x32, 0x33, 0x3C, 0x3D, 0x44 };
    for (size_t i = 0; i < sizeof on / sizeof on[0]; i++) *(uint8_t*)G(s + on[i]) = plain || rnd_below(5) != 0;
    *(uint8_t*)G(s + 0x39) = !plain && rnd_below(8) == 0;
    return s;
}

static void walk_setup(int plain) {
    static const uint32_t instance[] = { 0x00614D90u, 0x006154C0u, 0x00614AB0u, WALK_FAKE + WALK_MOVING, 0x00614C00u };
    static const uint32_t space[] = { 0x004A38D0u, 0x004A3A30u, 0x004A3820u, 0x0046A140u, 0x0049F540u };
    static const uint32_t query[] = { 0x004A3E20u, 0x004A3A30u, 0x004A3820u, 0x0046A140u, 0x0049F540u };
    uint32_t left = WALK_PARTS, polyhedron, other, box, null_table, camera, main_renderer;
    memset(G(ARENA), 0, 0x40000);
    g_arena = ARENA;
    g_log_base = alloc(0x20000);
    g_log_end = g_log_base + 0x20000;
    g_walk.small_null = !plain && rnd_below(8) == 0;
    g_walk.entity = alloc(0x140);
    walk_partition_table(WALK_INSTANCE, instance);
    walk_partition_table(g_walk.entity, instance);
    walk_partition_table(WALK_SPACE, space);
    walk_partition_table(WALK_QUERY, query);
    put32(WALK_MESH + 4, WALK_FAKE + WALK_RELEASE), put32(WALK_MESH + 8, 0x0048AFE0u);
    put32(WALK_MESH + 0x20, 0x0048B040u), put32(WALK_MESH + 0x6C, WALK_FAKE + WALK_RENDER);
    null_table = alloc(0x80);
    put32(null_table + 4, WALK_FAKE + WALK_RELEASE);
    put32(WALK_NULL, null_table), put32(WALK_NULL + 4, g_walk.small_null ? 1 + rnd_below(8) : 0x3FFFFFFFu);
    box = alloc(0x80);
    put32(box + 8, 0x00631610u), put32(box + 0x3C, 0x00485390u), put32(box + 0x6C, 0x004D24E0u);
    polyhedron = alloc(0x80), other = alloc(0x80);
    put32(polyhedron + 0x2C, 0x004A7310u);
    put32(other + 0x2C, WALK_FAKE + WALK_SIDE);
    put32(0x006634E8u, rnd_below(7));
    putf(0x006634ECu, rnd_range(0.5f, 4.0f)), putf(0x006634F0u, rnd_range(0.5f, 4.0f));
    putf(0x0066FBB8u, walk_float(-10.0f, 10.0f)), putf(0x0066FBBCu, walk_float(-10.0f, 10.0f));
    *(uint8_t*)G(0x0066CC9Au) = plain || rnd_below(6) != 0;
    put32(0x0066976Cu, rnd()), put32(0x00741108u, rnd());

    g_walk.renderer = alloc(16);
    put32(g_walk.renderer, walk_settings(plain));
    main_renderer = rnd_below(4) ? g_walk.renderer : alloc(16);
    if (main_renderer != g_walk.renderer) put32(main_renderer, walk_settings(plain));
    put32(0x006D2224u, main_renderer);
    g_walk.context = alloc(0x50), g_walk.inverse = alloc(0x30);
    camera = alloc(0x140);
    put32(g_walk.context + 8, camera);
    for (uint32_t k = 0; k < 12; k++) putf(g_walk.context + 0xC + 4 * k, walk_float(k < 9 ? -1.0f : -20.0f, k < 9 ? 1.0f : 20.0f));
    put32(camera + 0xD0, walk_volume(plain ? 6 : rnd_below(7), polyhedron, other, plain ? 1.0f : 40.0f));
    putf(camera + 0x128, 320.0f);
    g_walk.count = plain ? 8 : rnd_below(5);
    g_walk.occluders = alloc(4 * g_walk.count + 16);
    for (uint32_t i = 0; i < g_walk.count; i++) {
        const uint32_t occluder = alloc(0x30);
        put32(occluder + 0x1C, walk_volume(plain ? 5 : rnd_below(6), polyhedron, other, 60.0f));
        put32(g_walk.occluders + 4 * i, occluder);
    }
    g_walk.side = rnd_below(4) ? 3u : rnd_below(4);
    g_walk.root = walk_tree(3, &left, box);
    put32(g_walk.root + 0x10, 0x10u);
}

static void walk_enter(void) {
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, g_walk.context), put32(STACK_TOP + 8, g_walk.inverse), put32(STACK_TOP + 0xC, g_walk.root);
    put32(STACK_TOP + 0x10, g_walk.count), put32(STACK_TOP + 0x14, g_walk.occluders), put32(STACK_TOP + 0x18, g_walk.side);
    g_esp = STACK_TOP, g_ecx = g_walk.renderer;
    g_eax = 0x11111111u, g_edx = 0x22222222u, g_ebx = 0x33333333u, g_esi = 0x44444444u, g_edi = 0x55555555u, g_ebp = 0x66666666u;
    g_cur_func = 0, g_backedges = 0, g_alias_entry = 0;
    g_log_at = g_log_base;
}

static int walk_registers(void) {
    return g_esp == STACK_TOP + 0x1Cu && g_ebx == 0x33333333u && g_esi == 0x44444444u && g_edi == 0x55555555u && g_ebp == 0x66666666u;
}

static void walk_case(unsigned long n) {
    uint32_t log_words;
    int registers;
    walk_setup(0);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    g_walk.kernel = 0;
    walk_enter();
    sub_00519B20();
    registers = walk_registers();
    log_words = (g_log_at - g_log_base) / 4;
    memcpy(g_after, G(REGION_LO), sizeof g_after);
    memcpy(G(REGION_LO), g_initial, sizeof g_initial);
    g_walk.kernel = 1;
    walk_enter();
    sub_00519B20();
    registers = registers && walk_registers() && !g_alias_entry;
    if (registers && (g_log_at - g_log_base) / 4 == log_words && !memcmp(g_after, G(REGION_LO), WALK_STACK_SAFE - REGION_LO)) return;
    if (g_walk.differences++ < 6) {
        uint32_t at = REGION_LO;
        while (at < WALK_STACK_SAFE && g_after[at - REGION_LO] == *(uint8_t*)G(at)) at++;
        printf("scene walk case %lu differs: registers %d, log %u and %u words, first byte at %08X (log from %08X)\n", n, registers,
               log_words, (g_log_at - g_log_base) / 4, at, g_log_base);
    }
}

static int walk_cases(unsigned long per_kind) {
    static uint8_t shared[REGION_HI - REGION_LO];
    scene_walk_stats_t st;
    double ns[2] = { 0 };
    unsigned long long visited = 0;
    memcpy(shared, G(REGION_LO), sizeof shared);
    g_fpu_cw = 0x027F;
    GSUB(0x00477A40) = sub_00477A40;
    scene_walk_lifted = lifted_sub_00519B20;
    scene_walk_reset_stats();
    for (unsigned long n = 0; n < per_kind * 4; n++) walk_case(n);
    scene_walk_stats(&st);
    printf("scene walk cases: %llu partitions: %llu left to the lifted body, %llu hidden, %llu out of range, %llu without a shape, "
           "%llu out of sight, %llu accepted; %lu renders, %lu cases differ\n", st.calls, st.retail, st.hidden, st.out_of_range,
           st.empty, st.out_of_sight, st.accepted, g_walk.renders, g_walk.differences);
    const int covered = st.retail && st.hidden && st.out_of_range && st.empty && st.out_of_sight && st.accepted && g_walk.renders;

    scene_walk_reset_stats();
    for (int scene = 0; scene < 16; scene++) {
        walk_setup(1);
        memcpy(g_initial, G(REGION_LO), sizeof g_initial);
        for (int kernel = 0; kernel < 2; kernel++) {
            memcpy(G(REGION_LO), g_initial, sizeof g_initial);
            g_walk.kernel = kernel;
            const double t0 = seconds();
            for (int i = 0; i < 200; i++) walk_enter(), sub_00519B20();
            ns[kernel] += (seconds() - t0) * 1e9;
        }
    }
    scene_walk_stats(&st);
    visited = st.calls;
    printf("benchmark: scene walk, %llu partitions (%llu accepted): lifted %.0f ns, host %.0f ns per partition\n", visited,
           st.accepted, ns[0] / (double)(visited ? visited : 1), ns[1] / (double)(visited ? visited : 1));
    memcpy(G(REGION_LO), shared, sizeof shared);
    return covered && !g_walk.differences && !g_walk.unexpected;
}
