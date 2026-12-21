#include "guest_abi.h"
#include "continuous_3d.h"
#include "early_transparent.h"
#include "guest_features.h"
#include "host_policy.h"
#include "jpt_game_version.h"
#include "jpt_geometry_bridge.h"
#include "jpt_groff.h"
#include "jpt_level_session.h"
#include "jpt_mesh.h"
#include "jpt_szdd.h"
#include "jpt_wtd.h"
#include "mesh_draw.h"
#include "override_registry.h"
#include "perf_sections.h"
#include "polygon_partition.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(ok) do { ++checks; if (!(ok)) { ++failures; fprintf(stderr, "line %u: %s\n", __LINE__, #ok); } } while (0)

enum { MESH = 0x40, POLYGON = 0x100, POINTS = 0x200, RING = 0x280, CORNERS = 0x300, SURFACE = 0x400, TEXTURE = 0x440 };
typedef struct {
    uint32_t base;
    uint8_t bytes[0x900];
} fixture_t;

uint32_t g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp, g_cur_func;
ptrdiff_t g_mem_base;
static fixture_t s_guest;
static recomp_func_t s_hook;
static override_entry_t s_entry;
static override_registry_t s_registry;
static unsigned s_calls, s_hook_logs;
static uint32_t s_stack, s_mesh, s_renderer;
static int s_perf_logging;
static char s_mesh_cost[4][160];
static unsigned s_mesh_cost_lines;
int host_perf_logging(void) { return s_perf_logging; }
int64_t perf_section_begin(void) { static int64_t now; return now += 1000; }
double perf_section_ms(int64_t begin, int64_t end) { return (double)(end - begin) / 1.0e6; }

void host_log(const char* tag, const char* format, ...) {
    if (!strcmp(tag, "geometry") && strstr(format, "CMesh::Render invoked")) ++s_hook_logs;
    if (!strcmp(tag, "geometry") && strstr(format, " calls (%.1f per frame)") && s_mesh_cost_lines < 4u) {
        va_list args;
        va_start(args, format);
        vsnprintf(s_mesh_cost[s_mesh_cost_lines++], sizeof s_mesh_cost[0], format, args);
        va_end(args);
    }
}

static int mesh_cost_line(const char* kind, const char* calls) {
    for (unsigned i = 0; i < s_mesh_cost_lines; ++i)
        if (strstr(s_mesh_cost[i], kind) && strstr(s_mesh_cost[i], calls)) return 1;
    return 0;
}

static uint32_t s_now;
static void press(int gameplay, int hardware) { geometry_guest_hotkey("Ctrl+F12", gameplay, hardware, s_now += 1000u); }

static void put(fixture_t* memory, uint32_t at, uint32_t value) { memcpy(memory->bytes + at, &value, 4); }

static int read_memory(void* ctx, uint32_t address, void* out, uint32_t size) {
    fixture_t* memory = (fixture_t*)ctx;
    if (address < memory->base || size > sizeof memory->bytes || address - memory->base > sizeof memory->bytes - size) return 0;
    memcpy(out, memory->bytes + (address - memory->base), size);
    return 1;
}

static int s_terrain_memory;
static uint32_t s_frame = 9, s_render_list, s_render_adds, s_persist;
int guest_readable(uint32_t address, uint32_t size) {
    if (s_terrain_memory) return address >= 0x00600000u && address < 0x00900000u && size <= 0x00900000u - address;
    return address >= s_guest.base && size <= sizeof s_guest.bytes &&
           address - s_guest.base <= sizeof s_guest.bytes - size;
}

int guest_read32(uint32_t address, uint32_t* value) {
    if (address == GVA(0x006D2224)) {
        *value = s_renderer;
        return 1;
    }
    if (address == GVA(0x006648F4)) {
        *value = s_frame;
        return 1;
    }
    if (s_render_list && address == GVA(0x00732F2C)) {
        *value = s_render_list;
        return 1;
    }
    return read_memory(&s_guest, address, value, sizeof *value);
}

static void original_mesh_render(void) {
    ++s_calls;
    CHECK(g_esp == s_stack && g_ecx == s_mesh);
    CHECK(g_eax == 1 && g_ebx == 2 && g_edx == 3 && g_esi == 4 && g_edi == 5 && g_ebp == 6);
    CHECK(g_flag_k == 2 && g_flag_a == 13 && g_flag_b == 23 && g_flag_cf == 1);
    if (s_render_list) s_render_list += s_render_adds;
    g_esp += 28;
    g_eax = 0xFACEu;
}

static recomp_func_t s_terrain_texture;
static void st_texture_lifted(void);
static void st_list_lifted(void);
static void st_render_lifted(void);
static recomp_func_t st_list_entry, st_render_entry;
int guest_override_install(uint32_t address, recomp_func_t replacement, recomp_func_t* original) {
    if (jpt_active_profile() && address == GVA(0x0049FB30)) {
        s_terrain_texture = replacement;
        *original = st_texture_lifted;
        return 1;
    }
    if (jpt_active_profile() && address == GVA(0x0049F3D0)) {
        st_list_entry = replacement;
        *original = st_list_lifted;
        return 1;
    }
    if (jpt_active_profile() && address == GVA(0x0051CF90)) {
        st_render_entry = replacement;
        *original = st_render_lifted;
        return 1;
    }
    return override_registry_install(&s_registry, address, replacement, original);
}

static void stable_entry(void) { s_hook(); }
recomp_func_t recomp_lookup(uint32_t va) { return va == s_entry.va ? stable_entry : NULL; }
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }
recomp_func_t recomp_lookup_import(uint32_t va) { (void)va; return NULL; }

static fixture_t fixture(uint32_t base) {
    static const float points[][3] = { { -1, 4, 1 }, { 1, 4, 1 }, { 1, 4, -1 }, { -1, 4, -1 } };
    fixture_t f = { 0 };
    f.base = base;
    put(&f, MESH + 0x18, 1);
    put(&f, MESH + 0x1C, base + POLYGON);
    put(&f, MESH + 0x30, 4);
    put(&f, MESH + 0x34, base + POINTS);
    memcpy(f.bytes + POINTS, points, sizeof points);
    put(&f, POLYGON, 4);
    put(&f, POLYGON + 4, base + RING);
    put(&f, POLYGON + 0x18, base + SURFACE);
    put(&f, SURFACE, base + TEXTURE);
    for (unsigned i = 0; i < 4; ++i) {
        put(&f, RING + i * 4, base + CORNERS + i * 32);
        put(&f, CORNERS + i * 32, base + POINTS + i * 12);
        put(&f, CORNERS + i * 32 + 0x1C, i);
    }
    return f;
}

static void decode_layout(const jpt_geometry_layout_t* layout, uint32_t base) {
    static const uint16_t expected[][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    fixture_t f = fixture(base);
    jpt_geometry_packet_t p = { 0 };
    p.mesh = base + MESH;
    CHECK(jpt_geometry_decode(&p, layout, read_memory, &f));
    CHECK(p.point_count == 4 && p.triangle_count == 2 && !memcmp(p.triangles, expected, sizeof expected));
    put(&f, TEXTURE + 0x28, 0x8);
    CHECK(!jpt_geometry_decode(&p, layout, read_memory, &f) && !p.triangle_count);
    f = fixture(base);
    put(&f, CORNERS + 0x1C, 4);
    CHECK(!jpt_geometry_decode(&p, layout, read_memory, &f));
    f = fixture(base);
    put(&f, MESH + 0x30, UINT32_MAX);
    CHECK(!jpt_geometry_decode(&p, layout, read_memory, &f));
    f = fixture(base);
    put(&f, MESH + 0x34, UINT32_MAX - 12u);
    CHECK(!jpt_geometry_decode(&p, layout, read_memory, &f));
    f = fixture(base);
    put(&f, RING + 4, base + CORNERS + 2 * 32);
    put(&f, RING + 8, base + CORNERS + 32);
    CHECK(!jpt_geometry_decode(&p, layout, read_memory, &f));
    f = fixture(base);
    put(&f, POINTS, 0x7FC00000u);
    CHECK(!jpt_geometry_decode(&p, layout, read_memory, &f));
}

static void test_projection(float width) {
    const float pose[] = { 0.25f, 0.5f, -0.25f, 1, 0, 0, 0, 1 };
    const float points[][3] = { { -1, 2, -1 }, { 1, 2, -1 }, { -1, 2, 1 }, { 1, 2, 1 }, { -2, 4, -1 }, { 1, 4, 0 } };
    jpt_geometry_packet_t p = { 0 };
    float m[4][4];
    p.viewport[2] = width;
    p.viewport[3] = 480;
    p.scale[0] = width / 2.0f;
    p.scale[1] = -240;
    p.origin[0] = width / 2.0f;
    p.origin[1] = 240;
    p.near_clip = 0.25f;
    p.far_clip = 1;
    CHECK(jpt_geometry_presence(pose, p.object_to_camera));
    for (unsigned i = 0; i < 12; ++i) p.object_to_camera[i] *= 0.2f;
    CHECK(jpt_geometry_clip_matrix(&p, width, 480, m));
    for (unsigned i = 0; i < 6; ++i) {
        const float* v = points[i];
        float clip[4];
        for (unsigned j = 0; j < 4; ++j) clip[j] = m[j][0]*v[0] + m[j][1]*v[1] + m[j][2]*v[2] + m[j][3];
        float x = p.origin[0] + p.scale[0] * (v[0] + pose[0]) / (v[1] + pose[1]);
        float y = p.origin[1] + p.scale[1] * (v[2] + pose[2]) / (v[1] + pose[1]);
        CHECK(fabsf((clip[0] / clip[3] + 1) * width / 2 - x) <= 2.0f);
        CHECK(fabsf((1 - clip[1] / clip[3]) * 240 - y) <= 2.0f);
        CHECK(clip[2] >= 0 && clip[2] <= clip[3]);
    }
    CHECK(m[2][3] < 0.0f);
}

static void test_lifetime(void) {
    CHECK(!jpt_geometry_enabled() && !jpt_geometry_consume(1, 1));
    jpt_geometry_toggle();
    jpt_geometry_packet_t* p = jpt_geometry_capture();
    p->world = 1;
    jpt_geometry_publish(1);
    CHECK(!jpt_geometry_consume(2, 1));
    p->world = 2;
    jpt_geometry_publish(1);
    CHECK(jpt_geometry_consume(2, 1) && !jpt_geometry_consume(2, 1));
    jpt_geometry_publish(1);
    jpt_geometry_invalidate();
    CHECK(!jpt_geometry_consume(2, 1));
    jpt_geometry_publish(1);
    CHECK(jpt_geometry_consume(2, 7) && p->device == 7);
    jpt_geometry_publish(1);
    jpt_geometry_toggle();
    CHECK(!jpt_geometry_enabled() && !jpt_geometry_consume(2, 7));
}

static void invoke_mesh(uint32_t caller, int captured) {
    s_calls = 0;
    g_cur_func = caller;
    g_esp = s_stack;
    g_ecx = s_mesh;
    g_eax = 1; g_ebx = 2; g_edx = 3; g_esi = 4; g_edi = 5; g_ebp = 6;
    g_flag_k = 2; g_flag_a = 13; g_flag_b = 23; g_flag_cf = 1;
    recomp_func_t render = recomp_resolve(s_entry.va);
    CHECK(render == stable_entry);
    if (render) render();
    CHECK(s_calls == 1 && g_eax == 0xFACEu && g_esp == s_stack + 28u);
    const jpt_geometry_packet_t* packet = jpt_geometry_consume(jpt_session_world_generation(), 3);
    CHECK(!!packet == captured);
    if (packet) CHECK(packet->mesh == s_mesh && packet->lod == s_mesh && packet->frame == 9 && packet->triangle_count == 2);
}

#define LIFT_HOOK(va) void lift_hook_##va(void);
#include "lift_hook_list.h"
#undef LIFT_HOOK

static unsigned releases;
float widescreen_pixels_per_metre(void) { return 320.0f; }
int guest_call_keep(uint32_t va, uint32_t self, const uint32_t* args, int count, uint32_t* result) {
    CHECK(va == GVA(0x00477B30) && !args && !count && !result && MEM32(self + 24u));
    ++releases;
    MEM32(self + 24u) = 0;
    return 1;
}

int guest_call_virtual(uint32_t self, uint32_t slot, const uint32_t* args, int count, uint32_t* result) {
    (void)self, (void)slot, (void)args, (void)count, (void)result;
    return 0;
}
uint32_t guest_persist(uint32_t size) {
    (void)size;
    return s_persist;
}
void guest_regs_save(guest_regs_t* out) { memset(out, 0, sizeof *out); }
void guest_regs_restore(const guest_regs_t* in) { (void)in; }

void host_stop_level(const char* message) {
    fprintf(stderr, "%s\n", message);
    abort();
}

static int visit(uint32_t partition, uint32_t mesh) {
    g_ebx = partition;
    g_edi = mesh;
    MEM32(g_ebp + 16u) = mesh;
    GHOOK(0x0051A343)();
    g_esp = s_stack;
    int refused = continuous_refuse(partition, GVA(0x00477B30));
    CHECK(g_esp == s_stack + (refused ? 4u : 0u));
    if (refused) CHECK(g_eax == 0);
    g_ecx = 0xABCD0001u;
    GHOOK(0x0051A516)();
    CHECK((g_ecx & ~255u) == 0xABCD0000u);
    return refused;
}

static uint32_t float_bits(float f) {
    uint32_t v;
    memcpy(&v, &f, sizeof v);
    return v;
}

static int traversal(uint32_t p, float distance, int shadow) {
    g_ebx = p;
    g_eax = 0;
    MEM32(g_ebp - 36u) = float_bits(distance * distance);
    if (shadow) GHOOK(0x00519B8C)();
    else GHOOK(0x00519B77)();
    return (g_eax & 255u) != 0;
}

static int admit_proxy(uint32_t p) {
    g_esi = p;
    g_eax = s_mesh;
    g_ecx = 2;
    GHOOK(0x006309D7)();
    CHECK(g_eax == s_mesh && g_esi == p && (g_ecx == 0 || g_ecx == 2));
    return g_ecx != 0;
}

static void test_render_ranges(void) {
    uint32_t b = s_guest.base, p = b + 0x80, group = b + 0x500, parent = b + 0x590;
    uint32_t scale = b + 0x620, camera = b + 0x640, poly = b + 0x680;
    uint32_t saved[] = { GVA(0x006D2224), GVA(0x006634EC), GVA(0x0066FBB8), MEM32(s_mesh) };
    s_guest = fixture(b);
    MEM32(s_mesh) = saved[3];
    GVA(0x006D2224) = b + 0x610;
    GVA(0x006634EC) = scale;
    GVA(0x0066FBB8) = camera;
    g_ebp = b + 0x750;
    MEM32(g_ebp - 40u) = MEM32(b + 0x610) = s_renderer;
    MEM32(s_renderer) = b + 0x190;
    MEM32(scale) = float_bits(4);
    MEM32(scale + 4u) = float_bits(1);
    MEM32(group) = VTABLE_PARTITION_SPACE;
    MEM32(parent) = MEM32(p) = VTABLE_INSTANCE;
    MEM32(group + 16u) = 16;
    MEM32(p + 16u) = MEM32(parent + 16u) = PARTITION_USES_MESH | 16u;
    MEM32(group + 32u) = parent;
    MEM32(parent + 36u) = group;
    MEM32(parent + 32u) = p;
    MEM32(p + 36u) = parent;
    MEM32(p + 40u) = MEM32(parent + 40u) = b + 0x800;
    MEM32(b + 0x808) = s_mesh;
    MEM16(parent + 6u) = (uint16_t)(float_bits(4) >> 16);
    MEM16(p + 6u) = (uint16_t)(float_bits(1024) >> 16);
    MEM16(p + 8u) = (uint16_t)(float_bits(64) >> 16);
    MEM16(p + 12u) = (uint16_t)(float_bits(4) >> 16);
    MEM32(parent + 48u) = float_bits(10);
    MEM32(p + 48u) = float_bits(30);
    MEM32(p + 56u) = float_bits(900);
    MEM32(p + 60u) = MEM32(p + 76u) = float_bits(1);
    continuous_configure(1, "1", 0);
    g_eax = p;
    g_ecx = group;
    GHOOK(0x00478D10)();
    CHECK(g_ecx == p);
    g_ecx = parent;
    GHOOK(0x00478DC0)();
    CHECK(g_ecx == p);
    CHECK(traversal(group, 93.99f, 0) && !traversal(group, 102, 0));
    CHECK(traversal(group, 37.99f, 1) && !traversal(group, 38.1f, 1));
    CHECK(traversal(parent, 83.99f, 0) && visit(parent, s_mesh));
    GHOOK(0x0051A4B9)();
    CHECK(g_edi == GVA(0x00669B90) && MEM32(g_ebp + 16u) == s_mesh &&
          MEM16(parent + 6u) == (float_bits(4) >> 16));
    GHOOK(0x0051A5E3)();
    CHECK(g_edi == s_mesh);
    CHECK(!traversal(p, 66, 0));
    g_eax = 1;
    GHOOK(0x00519B77)();
    CHECK(visit(p, s_mesh));
    GHOOK(0x0051A4B9)();
    CHECK(g_edi == s_mesh);
    MEM32(p + 48u) = float_bits(50);
    continuous_bounds_changed(p);
    CHECK(traversal(group, 113.99f, 0));
    CHECK(admit_proxy(p));
    MEM32(b + 0x808) = b + SURFACE;
    CHECK(!admit_proxy(p));
    MEM32(b + 0x808) = s_mesh;
    MEM32(camera) = float_bits(114);
    CHECK(!admit_proxy(p));
    MEM32(camera) = float_bits(113);
    CHECK(admit_proxy(p));
    MEM32(parent + 16u) |= 1;
    CHECK(!admit_proxy(p));
    MEM32(parent + 16u) = 0;
    CHECK(!admit_proxy(p));
    MEM32(parent + 16u) = 16;
    MEM32(b + TEXTURE + 40u) = 8;
    CHECK(!admit_proxy(p));
    MEM32(b + TEXTURE + 40u) = 64;
    CHECK(!admit_proxy(p));
    MEM32(b + TEXTURE + 40u) = 0;
    MEM32(p + 16u) |= PARTITION_ALWAYS_FACE;
    CHECK(!admit_proxy(p));
    MEM32(p + 16u) &= ~PARTITION_ALWAYS_FACE;
    CHECK(admit_proxy(p));
    MEM32(p + 60u) = 0;
    CHECK(!admit_proxy(p));
    MEM32(p + 60u) = float_bits(1);
    continuous_configure(1, "1", 0);
    CHECK(admit_proxy(p));
    for (int delta = -1; delta <= 1; ++delta) {
        g_esi = poly;
        g_eax = MEM32(poly + 8u) = 0x10Cu;
        g_ecx = MEM32(poly + 52u) = float_bits(4.0f + 0.25f * (float)delta);
        GHOOK(0x0053A76D)();
        CHECK(g_ecx > float_bits(4) && MEM32(poly + 8u) == 0x10Cu &&
              MEM32(poly + 52u) == float_bits(4.0f + 0.25f * (float)delta));
    }
    g_eax = 4;
    g_ecx = float_bits(1);
    GHOOK(0x0053A76D)();
    CHECK(g_ecx == float_bits(1));
    continuous_configure(1, "1", 1);
    g_esp = s_stack;
    g_ebp = g_edi = poly;
    MEM8(g_esp + 40u) = MEM8(poly + 114u) = 1;
    MEM32(poly + 12u) = b + TEXTURE;
    MEM32(b + TEXTURE + 32u) = 4;
    MEM32(b + TEXTURE + 8u) = b + 0x810;
    MEM32(b + 0x818) = MEM32(b + 0x81C) = 64;
    GHOOK(0x0053A8E6)();
    CHECK(g_ecx > float_bits(4));
    g_ebx = 1;
    for (unsigned level = 0; level < 4; ++level) {
        g_eax = level;
        GHOOK(0x0053A985)();
        CHECK(g_eax == 0);
    }
    g_eax = 2;
    MEM32(poly + 8u) |= 64;
    GHOOK(0x0053A985)();
    CHECK(g_eax == 2);
    MEM32(poly + 8u) = 12;
    g_ebx = 0;
    GHOOK(0x0053A985)();
    CHECK(g_eax == 2);
    g_ebx = 1;
    continuous_configure(1, "1", 0);
    GHOOK(0x0053A985)();
    CHECK(g_eax == 2);
    continuous_configure(1, "1", 1);
    MEM32(b + TEXTURE + 8u) = GVA(0x00669B90);
    GHOOK(0x0053A985)();
    CHECK(g_eax == 2);
    continuous_configure(0, "1", 0);
    g_eax = 12;
    g_ecx = float_bits(3);
    GHOOK(0x0053A76D)();
    CHECK(g_ecx == float_bits(3));
    GVA(0x006D2224) = saved[0];
    GVA(0x006634EC) = saved[1];
    GVA(0x0066FBB8) = saved[2];
}

static void test_continuous(unsigned lift) {
    static const uint32_t planted[] = { 0x0064C818u, 0x0064DA84u, 0x0064FA84u };
    static const uint32_t animated[] = { 0x0064C78Cu, 0x0064D9F4u, 0x0064F9F4u };
    const uint32_t b = s_guest.base, p = b + 0x80, group = b + 0x460, inner = b + 0x490;
    const uint32_t saved = GVA(0x006D2224);
    GVA(0x006D2224) = b + 0x504;
    g_ebp = b + 0x600;
    MEM32(g_ebp - 40u) = MEM32(b + 0x504) = s_renderer;
    MEM32(p + 16u) = PARTITION_USES_MESH | PARTITION_CACHE_NEVER;
    MEM32(group) = MEM32(inner) = VTABLE_PARTITION_SPACE;
    MEM32(group + 32u) = inner;
    MEM32(inner + 32u) = p;
    MEM32(p + 36u) = inner;
    MEM32(p + 24u) = b + 0x400;
    continuous_configure(1, NULL, 1);
    CHECK(!continuous_active() && !visit(p, s_mesh) && (g_ecx & 1u));
    continuous_configure(1, "cache", 1);
    CHECK(!continuous_active() && !visit(p, s_mesh) && MEM32(p + 24u) == b + 0x400);
    continuous_configure(0, "1", 1);
    CHECK(!visit(p, s_mesh) && (g_ecx & 1u));
    continuous_configure(1, "0", 0);
    CHECK(!visit(group, 0) && (g_ecx & 1u));
    continuous_configure(1, "1", 1);
    releases = 0;
    const float distances[] = { 400, 50, 10, 50, 400 };
    for (unsigned i = 0; i < 5; ++i) {
        float d = distances[i] * distances[i];
        memcpy((void*)ADDR(g_ebp - 36u), &d, 4);
        MEM32(b + CORNERS + 24u) = 0x3F000000u + i;
        MEM32(p + 4u) = i % 2 ? 0x4000u : 0x3F80u;
        CHECK(visit(group, 0) && (g_ecx & 1u));
        GHOOK(0x0051A5E3)();
        CHECK(visit(inner, 0) && (g_ecx & 1u));
        GHOOK(0x0051A5E3)();
        CHECK(visit(p, s_mesh) && !(g_ecx & 1u));
        CHECK(!MEM32(p + 24u) && releases == 1);
        GHOOK(0x0051A5E3)();
        CHECK(!continuous_refuse(p, GVA(0x00477B30)));
    }
    g_ecx = p;
    GHOOK(0x00475AC0)();
    jpt_session_level_begin(JPT_REASON_TRANSITION, "ij.scn", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    CHECK(visit(p, s_mesh) && !(g_ecx & 1u));
    jpt_session_level_begin(JPT_REASON_LOAD_SAVE, "ij.scn", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    CHECK(visit(p, s_mesh) && !(g_ecx & 1u));
    s_guest.bytes[0x838] = 2;
    CHECK(!visit(p, s_mesh) && (g_ecx & 1u));
    s_guest.bytes[0x838] = 0;
    CHECK(!visit(p, b + SURFACE) && (g_ecx & 1u));
    MEM32(b + SURFACE) = animated[lift];
    CHECK(!visit(p, b + SURFACE) && (g_ecx & 1u));
    MEM32(p + 16u) |= PARTITION_ALWAYS_FACE;
    CHECK(!visit(p, s_mesh) && (g_ecx & 1u));
    MEM32(p + 16u) &= ~PARTITION_ALWAYS_FACE;
    s_guest.bytes[0x838] = 2;
    MEM32(p + 16u) |= PARTITION_HARDWARE_ABLE;
    CHECK(visit(p, s_mesh) && !(g_ecx & 1u));
    MEM32(p + 16u) &= ~PARTITION_HARDWARE_ABLE;
    s_guest.bytes[0x838] = 0;
    MEM32(b + SURFACE) = planted[lift];
    CHECK(visit(p, b + SURFACE) && !(g_ecx & 1u));
    s_guest.bytes[0x680 + 0x39] = 1;
    CHECK(!visit(p, s_mesh) && (g_ecx & 1u));
    s_guest.bytes[0x680 + 0x39] = 0;
    continuous_configure(1, "0", 1);
    CHECK(!visit(p, s_mesh) && (g_ecx & 1u));
    CHECK(!continuous_active());
    GVA(0x006D2224) = saved;
}

/* The game leaves a frame whose list holds no mesh polygon before the host's flush, so nothing may be queued until a
 * mesh the game rendered in the scene has added one: an accepted mesh out of view adds none. */
static void test_queue_opens(uint32_t caller) {
    static const float ahead[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0.5f, 0 };
    const unsigned world = jpt_session_world_generation();
    jpt_mesh_t mesh;
    jpt_mesh_lighting_t light;
    memset(&mesh, 0, sizeof mesh);
    memset(&light, 0, sizeof light);
    light.game_frame = 1;
    s_persist = s_guest.base + 0x8C0u;
    mesh_draw_install(1);
    CHECK(mesh_draw_enabled());
    s_render_list = 40;
    s_render_adds = 0;
    s_frame = 20;
#define OFFER() mesh_draw_offer(&mesh, &light, 0, 0, ahead, NULL, world, s_frame)
    CHECK(OFFER() == MESH_DRAW_FIRST && OFFER() == MESH_DRAW_FIRST);
    invoke_mesh(caller, 0);
    CHECK(OFFER() == MESH_DRAW_FIRST);
    s_render_adds = 3;
    invoke_mesh(caller + 4u, 0);
    CHECK(OFFER() == MESH_DRAW_FIRST);
    invoke_mesh(caller, 0);
    CHECK(OFFER() == MESH_DRAW_CAMERA && OFFER() == MESH_DRAW_CAMERA);
    s_frame++;
    CHECK(OFFER() == MESH_DRAW_FIRST);
    mesh_draw_game_drew(world, s_frame);
    CHECK(OFFER() == MESH_DRAW_CAMERA);
    CHECK(mesh_draw_offer(&mesh, &light, 0, 0, ahead, NULL, world + 1u, s_frame) == MESH_DRAW_FIRST);
#undef OFFER
    mesh_draw_install(0);
    mesh_draw_reset_stats();
    s_render_list = s_render_adds = s_persist = 0;
    s_frame = 9;
}

static void test_guest_hook(const jpt_game_version_t* version, unsigned lift) {
    static const uint32_t mesh_types[] = { 0x0064C540u, 0x0064D7A8u, 0x0064F7A8u };
    static const uint32_t instance_types[] = { 0x0064B22Cu, 0x0064C490u, 0x0064E490u };
    static const uint32_t callers[] = { 0x00519B20u, 0x004FFAB0u, 0x00500FA0u };
    static const float viewport[2] = { 640, 480 };
    static const float projection[8] = { 320, 320, -240, 240, .1f, 1, 0, .01f };
    static const float presence[8] = { 6, 20, 9, 1, 0, 0, 0, 1 };
    static const float transform[12] = { .1f, 0, 0, 0, .1f, 0, 0, 0, .1f, 0, .5f, 0 };
    char error[250];
    jpt_profile_reset();
    CHECK(jpt_profile_activate(version, error, sizeof error));
    if (!jpt_active_profile()) return;
    const uint32_t base = sizeof(void*) == 4 ? (uint32_t)(uintptr_t)s_guest.bytes : 0x72220000u;
    s_guest = fixture(base);
    g_mem_base = (ptrdiff_t)((uintptr_t)s_guest.bytes - (uintptr_t)s_guest.base);
    s_mesh = base + MESH;
    s_renderer = base + 0x150u;
    s_stack = base + 0x770u;
    put(&s_guest, MESH, mesh_types[lift]);
    put(&s_guest, 0x80, instance_types[lift]);
    put(&s_guest, 0xA8, base + 0x800u);
    put(&s_guest, 0x80C, base + 0x830u);
    put(&s_guest, 0xAC, 0x246810ACu);
    put(&s_guest, 0xB0, s_renderer);
    put(&s_guest, 0xB8, base + 0x540u);
    float view[12];
    memcpy(view, transform, sizeof view);
    for (unsigned i = 0; i < 3; ++i) view[9u + i] -= .1f * presence[i];
    memcpy(s_guest.bytes + 0xBC, view, sizeof view);
    s_guest.bytes[0xF0] = 1;
    put(&s_guest, 0x150, base + 0x680u);
    put(&s_guest, 0x114, base + 0x120u);
    memcpy(s_guest.bytes + 0x120, presence, sizeof presence);
    memcpy(s_guest.bytes + 0x540 + 0x74, viewport, sizeof viewport);
    s_guest.bytes[0x540 + 0xA8] = 1;
    memcpy(s_guest.bytes + 0x540 + 0x104, projection, sizeof projection);
    memcpy(s_guest.bytes + 0x710, transform, sizeof transform);
    put(&s_guest, 0x774, base + 0x80u);
    put(&s_guest, 0x778, base + 0xB0u);
    put(&s_guest, 0x77C, base + 0xD0u);
    put(&s_guest, 0x780, base + 0x710u);
    jpt_session_level_begin(JPT_REASON_NEW_GAME, "be.scn", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    s_hook_logs = 0;
    s_hook = original_mesh_render;
    s_entry = (override_entry_t){ GVA(0x005194F0), &s_hook, original_mesh_render, OVERRIDE_OPTIONAL, OVERRIDE_UNUSED };
    s_registry = (override_registry_t){ .entries = &s_entry, .count = 1, .target_verified = 1 };
    s_perf_logging = 1;
    s_mesh_cost_lines = 0;
    geometry_guest_install();
    CHECK(s_entry.state == OVERRIDE_INSTALLED && s_hook_logs == 0);
    invoke_mesh(callers[lift], 0);
    CHECK(s_hook_logs == 1);
    CHECK(key_policy(0x100, 0x7B, 0, 1, 0) == KEY_HOST_GEOMETRY && key_policy(0x100, 0x7A, 0, 1, 0) == KEY_TO_GAME);
    press(0, 1);
    press(1, 0);
    CHECK(!jpt_geometry_enabled());
    press(1, 1);
    char status[250];
    CHECK(jpt_geometry_status(status, sizeof status, "test") && strstr(status, "Aim the center"));
    invoke_mesh(callers[lift] + 4u, 0);
    s_guest.bytes[0x680 + 0x39] = 1;
    invoke_mesh(callers[lift], 0);
    s_guest.bytes[0x680 + 0x39] = 0;
    put(&s_guest, MESH, mesh_types[lift] + 4u);
    invoke_mesh(callers[lift], 0);
    put(&s_guest, MESH, mesh_types[lift]);
    s_guest.bytes[0x838] = 2;
    invoke_mesh(callers[lift], 0);
    s_guest.bytes[0x838] = 0;
    invoke_mesh(callers[lift], 1);
    CHECK(jpt_geometry_status(status, sizeof status, "test") && strstr(status, "246810AC"));
    {
        const jpt_geometry_stats_t* stats = jpt_geometry_stats();
        CHECK(stats->hooks == 5 && stats->scene_hooks == 4 && stats->candidates == 3 && stats->offered == 1);
        CHECK(stats->rejected[JPT_GEOMETRY_REJECT_PASS] == 2 && stats->rejected[JPT_GEOMETRY_REJECT_TYPE] == 1 &&
              stats->rejected[JPT_GEOMETRY_REJECT_MOVABLE] == 1);
        CHECK(strstr(status, "mesh calls 5 (scene 4) | candidates 3"));
    }
    CHECK(jpt_geometry_target(jpt_session_world_generation()) == base + 0x80u);
    geometry_guest_summary();
    CHECK(s_mesh_cost_lines == 4u);
    CHECK(mesh_cost_line("static meshes", "2 calls") && mesh_cost_line("movable meshes", "1 calls") &&
          mesh_cost_line("other shapes", "1 calls") && mesh_cost_line("other passes", "2 calls"));
    CHECK(mesh_cost_line("static meshes", "2 polygons"));
    s_mesh_cost_lines = 0;
    geometry_guest_summary();
    CHECK(s_mesh_cost_lines == 0u);
    press(1, 1);
    CHECK(!jpt_geometry_status(status, sizeof status, "test"));
    test_queue_opens(callers[lift]);
    test_continuous(lift);
    test_render_ranges();
}

static void test_aim(void) {
    static const float ring[][3] = { { -1, 4, 1 }, { 1, 4, 1 }, { 0, 4, .5f }, { 0, 4, -1 } };
    jpt_geometry_packet_t near_miss = { 0 }, exact = { 0 };
    near_miss.point_count = 4;
    near_miss.triangle_count = 1;
    memcpy(near_miss.points, ring, sizeof ring);
    near_miss.triangles[0][0] = 0;
    near_miss.triangles[0][1] = 1;
    near_miss.triangles[0][2] = 2;
    near_miss.object_to_camera[0] = near_miss.object_to_camera[4] = near_miss.object_to_camera[8] = .1f;
    near_miss.viewport[2] = 640;
    near_miss.viewport[3] = 480;
    near_miss.scale[0] = near_miss.origin[0] = 320;
    near_miss.scale[1] = -240;
    near_miss.origin[1] = 240;
    near_miss.near_clip = .1f;
    near_miss.far_clip = 1;
    near_miss.world = jpt_session_world_generation();
    near_miss.instance = 1;
    float gap = 1, depth = 0;
    CHECK(jpt_geometry_hit(&near_miss) == 0 && jpt_geometry_aim(&near_miss, &gap, &depth) && gap == 0 && depth > 0);
    exact = near_miss;
    exact.instance = 2;
    exact.triangles[0][2] = 3;
    exact.object_to_camera[10] = .3f;
    CHECK(jpt_geometry_hit(&exact) > 0);
    near_miss.object_to_camera[9] = 10;
    CHECK(jpt_geometry_aim(&near_miss, &gap, &depth) && gap > 1.0f);
    near_miss.object_to_camera[9] = 0;
    press(1, 1);
    CHECK(jpt_geometry_offer(&near_miss) && !jpt_geometry_offer(&near_miss));
    CHECK(jpt_geometry_offer(&exact));
    const jpt_geometry_packet_t* chosen = jpt_geometry_consume(near_miss.world, 1);
    CHECK(chosen && chosen->instance == 2);
    press(1, 1);
    CHECK(!jpt_geometry_enabled());
    geometry_guest_hotkey("Ctrl+F12", 1, 1, s_now + 1000u);
    geometry_guest_hotkey("Ctrl+F12", 1, 1, s_now + 1100u);
    CHECK(jpt_geometry_enabled());
    geometry_guest_hotkey("Ctrl+F12", 1, 1, s_now + 2000u);
    CHECK(!jpt_geometry_enabled());
    s_now += 2000u;
}

static void test_retail_picker(const jpt_game_version_t* version, const char* level, const char* name) {
    char path[180];
    snprintf(path, sizeof path, "game/versions/%s/data/%s", version->id, level);
    FILE* fp = fopen(path, "rb");
    if (!fp) {
        printf("Retail geometry fixture unavailable for %s\n", version->id);
        return;
    }
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    const long length = ftell(fp);
    uint8_t* bytes = length > 0 && length < 64 * 1024 * 1024 ? malloc((size_t)length) : NULL;
    const int loaded = bytes && fseek(fp, 0, SEEK_SET) == 0 && fread(bytes, 1, (size_t)length, fp) == (size_t)length;
    fclose(fp);
    CHECK(loaded);
    if (!loaded) {
        free(bytes);
        return;
    }
    size_t size = (size_t)length;
    if (jpt_szdd_is(bytes, size)) {
        uint8_t* expanded = jpt_szdd_expand(bytes, size, &size);
        free(bytes);
        bytes = expanded;
    }
    char reason[200];
    jpt_groff_t* grf = bytes ? jpt_groff_open(level, bytes, size, reason, sizeof reason) : NULL;
    CHECK(grf != NULL);
    int found = 0;
    if (grf) {
        if (!strcmp(name, "Vcanopy03-72")) {
            static const char* const movable[] = {
                "TPV_RockMR_A-75", "TPV_RockMR_B-46", "TPVtoniarock00-84", "TRocB_16InchDia-93",
                "TPV_RockMR_A-76", "TPV_RockMR_B-47", "Vstickj00-03", "Vmossylog00-05"
            };
            static const struct { const char* name; unsigned points, triangles; } models[] = {
                { "Vcanopy03-72", 148, 199 }, { "$Vcanopy50~JR11-00", 80, 59 },
                { "$Vcanopy50~JR12-00", 62, 44 }, { "Vbillboard_IJ19-09", 4, 2 }
            };
            unsigned seen = 0, physical = 0;
            for (unsigned index = 0; index < jpt_groff_object_count(grf); ++index) {
                jpt_groff_object_t obj;
                jpt_groff_object(grf, index, &obj);
                for (unsigned j = 0; j < sizeof movable / sizeof movable[0]; ++j) {
                    if (!obj.name || strcmp(obj.name, movable[j])) continue;
                    jpt_groff_value_t field;
                    float* points = NULL;
                    uint32_t* triangles = NULL;
                    unsigned n, faces;
                    CHECK(obj.type && !strcmp(obj.type, "CInstance"));
                    CHECK(jpt_groff_value_named(grf, obj.values, "Moveable", &field) && field.number);
                    CHECK(jpt_groff_value_named(grf, obj.values, "Tangible", &field) && field.number);
                    CHECK(jpt_groff_object_mesh(grf, index, &points, &n, &triangles, &faces) && n && faces);
                    free(points);
                    free(triangles);
                    physical |= 1u << j;
                }
                for (unsigned j = 0; j < sizeof models / sizeof models[0]; ++j) {
                    if (!obj.name || strcmp(obj.name, models[j].name)) continue;
                    float* points;
                    uint32_t* triangles;
                    unsigned n, faces;
                    jpt_groff_value_t field;
                    CHECK(jpt_groff_object_mesh(grf, index, &points, &n, &triangles, &faces));
                    CHECK(n == models[j].points && faces == models[j].triangles);
                    free(points);
                    free(triangles);
                    if (j == 3) {
                        CHECK(jpt_groff_value_named(grf, obj.values, "AlwaysFace", &field) && field.number);
                        CHECK(!jpt_groff_value_named(grf, obj.values, "Detail1", &field));
                    } else if (!j) {
                        CHECK(jpt_groff_value_named(grf, obj.values, "Detail1", &field) && field.text && !strcmp(field.text, models[1].name));
                        CHECK(jpt_groff_value_named(grf, obj.values, "Detail2", &field) && field.text && !strcmp(field.text, models[2].name));
                    }
                    seen |= 1u << j;
                }
            }
            CHECK(seen == 15);
            CHECK(physical == 255);
        }
        for (unsigned index = 0; index < jpt_groff_object_count(grf); ++index) {
            jpt_groff_object_t object;
            jpt_groff_object(grf, index, &object);
            if (!object.name || strcmp(object.name, name)) continue;
            float* points = NULL;
            uint32_t* indices = NULL;
            unsigned n_points = 0, n_triangles = 0;
            found = 1;
            const int loaded_mesh = jpt_groff_object_mesh(grf, index, &points, &n_points, &indices, &n_triangles);
            CHECK(loaded_mesh && n_points <= JPT_GEOMETRY_POINTS && n_triangles <= JPT_GEOMETRY_TRIANGLES);
            if (loaded_mesh && n_triangles && n_points <= JPT_GEOMETRY_POINTS && n_triangles <= JPT_GEOMETRY_TRIANGLES) {
                jpt_geometry_packet_t p = { 0 };
                p.instance = index + 1;
                p.world = jpt_session_world_generation();
                p.point_count = n_points;
                p.triangle_count = n_triangles;
                p.object_to_camera[0] = p.object_to_camera[4] = p.object_to_camera[8] = .01f;
                p.viewport[2] = 640; p.viewport[3] = 480;
                p.scale[0] = p.origin[0] = 320;
                p.scale[1] = -240; p.origin[1] = 240;
                p.near_clip = .01f; p.far_clip = 1;
                memcpy(p.points, points, n_points * sizeof p.points[0]);
                for (unsigned i = 0; i < n_triangles; ++i)
                    for (unsigned j = 0; j < 3; ++j) p.triangles[i][j] = (uint16_t)indices[i * 3 + j];
                for (unsigned i = 0; i < 3; ++i)
                    p.object_to_camera[9 + i] = -.01f * (p.points[indices[0]][i] + p.points[indices[1]][i] + p.points[indices[2]][i]) / 3;
                p.object_to_camera[10] += .6f;
                float offset = p.object_to_camera[9];
                p.object_to_camera[0] = p.object_to_camera[4] = -.01f;
                p.object_to_camera[9] = -offset;
                p.object_to_camera[10] = 1.2f - p.object_to_camera[10];
                float gap, depth;
                CHECK(jpt_geometry_aim(&p, &gap, &depth) && depth > 0);
                p.object_to_camera[0] = p.object_to_camera[4] = .01f;
                p.object_to_camera[9] = offset;
                p.object_to_camera[10] = 1.2f - p.object_to_camera[10];
                press(1, 1);
                CHECK(jpt_geometry_offer(&p));
                p.instance++;
                p.object_to_camera[10] -= .2f;
                CHECK(jpt_geometry_offer(&p));
                p.instance++;
                p.object_to_camera[9] += 1;
                CHECK(!jpt_geometry_offer(&p));
                const jpt_geometry_packet_t* chosen = jpt_geometry_consume(p.world, 1);
                CHECK(chosen && chosen->instance == p.instance - 1);
                press(1, 1);
            }
            free(points);
            free(indices);
            break;
        }
        jpt_groff_close(grf);
    }
    CHECK(found);
    free(bytes);
}

static void put_bits(uint8_t* out, size_t* at, uint32_t value, unsigned count) {
    while (count--) {
        const unsigned bit = 31u - (unsigned)(*at & 31u);
        if ((value >> count) & 1u) out[(*at >> 5) * 4u + bit / 8u] |= (uint8_t)(1u << (bit & 7u));
        ++*at;
    }
}

/* A 132-byte file whose nodes share their bits describes over a thousand million nodes. */
static void test_terrain_node_limit(void) {
    const int32_t quad[4] = { 0, 0, 1 << 20, 1 << 20 };
    float mapping[19] = { 0 };
    uint8_t file[132] = { 0 }, raw[sizeof mapping];
    char problem[160] = { 0 };
    size_t at = 0;
    for (int i = 4; i < 19; i++) mapping[i] = 1.0f;
    memcpy(raw, mapping, sizeof raw);
    memcpy(raw, quad, sizeof quad);
    put_bits(file, &at, 1001u, 16);
    for (int i = 0; i < 3; i++) put_bits(file, &at, 1u, 32);
    for (size_t i = 0; i < sizeof raw; i++) put_bits(file, &at, raw[i], 8);
    put_bits(file, &at, 1u, 1);
    put_bits(file, &at, 1u, 30);
    put_bits(file, &at, 1u, 30);
    put_bits(file, &at, 0u, 6);
    while (at < sizeof file * 8u) put_bits(file, &at, 1u, 1);
    CHECK(!jpt_wtd_open(file, sizeof file, problem, sizeof problem));
    CHECK(strstr(problem, "malformed") != NULL);
}

static int edge_key_less(const void* a, const void* b) {
    const uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

/* STABLE-WORLD-E7B4C9: the full-detail terrain mesh is camera independent, covers the quad once and has no T-junctions. */
static void test_stable_terrain(const jpt_game_version_t* version) {
    char path[180], problem[160];
    snprintf(path, sizeof path, "game/versions/%s/data/ij.wtd", version->id);
    FILE* fp = fopen(path, "rb");
    if (!fp) {
        printf("Retail terrain fixture unavailable for %s\n", version->id);
        return;
    }
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    const long length = ftell(fp);
    uint8_t* bytes = length > 0 && length < 64 * 1024 * 1024 ? malloc((size_t)length) : NULL;
    const int loaded = bytes && fseek(fp, 0, SEEK_SET) == 0 && fread(bytes, 1, (size_t)length, fp) == (size_t)length;
    fclose(fp);
    CHECK(loaded);
    jpt_wtd_t* wtd = loaded ? jpt_wtd_open(bytes, (size_t)length, problem, sizeof problem) : NULL;
    free(bytes);
    CHECK(wtd != NULL);
    if (!wtd) return;
    jpt_wtd_info_t info;
    jpt_wtd_describe(wtd, &info);
    CHECK(info.decoded_nodes == info.nodes && info.nodes == 60817u);
    CHECK(info.decoded_vertices == info.vertices && info.vertices == 52122u);
    jpt_wtd_mesh_t m;
    CHECK(jpt_wtd_mesh(wtd, &m));
    CHECK(m.index_count == 3u * 121159u && m.point_count == 60637u && m.node_count == info.nodes);
    CHECK(m.nodes && m.nodes[0].first == 0 && m.nodes[0].count == m.index_count);
    const uint32_t tris = m.index_count / 3u;
    uint64_t* edges = m.indices ? malloc((size_t)m.index_count * sizeof *edges) : NULL;
    CHECK(edges != NULL);
    if (!edges) {
        jpt_wtd_mesh_free(&m);
        jpt_wtd_close(wtd);
        return;
    }
    const float qx0 = (float)info.quad_x0 * info.quad_to_world[0] + info.quad_to_world[1];
    const float qy0 = (float)info.quad_y0 * info.quad_to_world[2] + info.quad_to_world[3];
    const float qx1 = (float)(info.quad_x0 + info.quad_size) * info.quad_to_world[0] + info.quad_to_world[1];
    const float qy1 = (float)(info.quad_y0 + info.quad_size) * info.quad_to_world[2] + info.quad_to_world[3];
    double area = 0;
    unsigned flat = 0, bad_index = 0, height_off = 0;
    for (uint32_t t = 0; t < tris; ++t) {
        const uint32_t* i = &m.indices[3u * t];
        if (i[0] >= m.point_count || i[1] >= m.point_count || i[2] >= m.point_count) {
            ++bad_index;
            continue;
        }
        const jpt_wtd_point_t *a = &m.points[i[0]], *b = &m.points[i[1]], *c = &m.points[i[2]];
        const double a2 = ((double)b->x - a->x) * ((double)c->y - a->y) - ((double)b->y - a->y) * ((double)c->x - a->x);
        flat += !(a2 > 0);
        area += a2 * .5;
        for (int k = 0; k < 3; ++k) {
            const uint32_t p = i[k], q = i[(k + 1) % 3];
            edges[3u * t + (uint32_t)k] = ((uint64_t)(p < q ? p : q) << 32) | (p < q ? q : p);
        }
    }
    CHECK(!bad_index && !flat);
    CHECK(fabs(area - ((double)qx1 - qx0) * ((double)qy1 - qy0)) < 1e-6 * fabs(((double)qx1 - qx0) * ((double)qy1 - qy0)));
    qsort(edges, m.index_count, sizeof *edges, edge_key_less);
    unsigned shared_by_more = 0, open_inside = 0;
    for (uint32_t e = 0; e < m.index_count;) {
        uint32_t run = 1;
        while (e + run < m.index_count && edges[e + run] == edges[e]) ++run;
        if (run > 2) ++shared_by_more;
        if (run == 1) {
            const jpt_wtd_point_t *a = &m.points[edges[e] >> 32], *b = &m.points[edges[e] & 0xFFFFFFFFu];
            const int border = (a->x == qx0 && b->x == qx0) || (a->x == qx1 && b->x == qx1) ||
                               (a->y == qy0 && b->y == qy0) || (a->y == qy1 && b->y == qy1);
            open_inside += !border;
        }
        e += run;
    }
    CHECK(!shared_by_more && !open_inside);
    for (uint32_t p = 0; p < m.point_count; p += 7u) {
        float z;
        if (!jpt_wtd_height(wtd, m.points[p].x, m.points[p].y, &z) || fabsf(z - m.points[p].z) > 1e-3f) ++height_off;
    }
    CHECK(!height_off);
    unsigned ranges_off = 0;
    for (uint32_t n = 0; n < m.node_count; ++n) {
        const jpt_wtd_mesh_node_t* node = &m.nodes[n];
        if (node->child < 0) continue;
        uint32_t sum = 0;
        for (int k = 0; k < 4; ++k) sum += m.nodes[node->child + k].count;
        ranges_off += m.nodes[node->child].first != node->first || sum != node->count;
    }
    CHECK(!ranges_off);
    jpt_wtd_mesh_t again;
    CHECK(jpt_wtd_mesh(wtd, &again));
    CHECK(again.index_count == m.index_count && !memcmp(again.indices, m.indices, (size_t)m.index_count * sizeof *m.indices) &&
          !memcmp(again.points, m.points, (size_t)m.point_count * sizeof *m.points));
    printf("Stable terrain %s: %u points, %u triangles, %u nodes\n", version->id, m.point_count, tris, m.node_count);
    jpt_wtd_mesh_free(&again);
    jpt_wtd_mesh_free(&m);
    free(edges);
    jpt_wtd_close(wtd);
}

#include "stable_terrain_cases.h"

static void test_player_build_keeps_lifted_render(const jpt_game_version_t* version) {
    char error[250];
    jpt_profile_reset();
    CHECK(jpt_profile_activate(version, error, sizeof error));
    if (!jpt_active_profile()) return;
    s_hook = original_mesh_render;
    s_entry = (override_entry_t){ GVA(0x005194F0), &s_hook, original_mesh_render, OVERRIDE_OPTIONAL, OVERRIDE_UNUSED };
    s_registry = (override_registry_t){ .entries = &s_entry, .count = 1, .target_verified = 1 };
    geometry_guest_install();
    CHECK(s_entry.state == OVERRIDE_UNUSED && s_hook == original_mesh_render);
    s_perf_logging = 1;
    geometry_guest_install();
    CHECK(s_entry.state == OVERRIDE_INSTALLED && s_hook != original_mesh_render);
    s_perf_logging = 0;
}

void (*polygon_partition_prepass)(uint32_t list);

typedef struct {
    uint8_t* m;
    uint32_t order[8], refuse;
    unsigned count, flagged;
} early_draws_t;

static int early_draw(uint32_t polygon, void* ctx) {
    early_draws_t* d = (early_draws_t*)ctx;
    d->flagged += d->m[polygon + EARLY_TRANSPARENT_PRERASTERIZED] != 0;
    if (d->count < 8) d->order[d->count] = polygon;
    d->count++;
    return polygon != d->refuse;
}

static void early_polygon(uint8_t* m, uint32_t p, uint32_t type, uint8_t accept, uint8_t prerasterized, uint32_t vertices, float far_z) {
    memcpy(m + p, &vertices, 4);
    m[p + EARLY_TRANSPARENT_ACCEPT] = accept;
    m[p + EARLY_TRANSPARENT_PRERASTERIZED] = prerasterized;
    memcpy(m + p + EARLY_TRANSPARENT_HARDWARE_TYPE, &type, 4);
    memcpy(m + p + EARLY_TRANSPARENT_MAX_Z, &far_z, 4);
}

static void test_early_transparent(void) {
    enum { LIST = 0x10, BASE = 0x100, N = 8 };
    static uint8_t m[BASE + N * EARLY_TRANSPARENT_POLYGON_SIZE];
    const uint32_t n = N, base = BASE;
    early_draws_t d;
    early_transparent_stats_t st;
    uint32_t p[N];
    memset(m, 0, sizeof m);
    memset(&d, 0, sizeof d);
    for (unsigned i = 0; i < N; i++) p[i] = BASE + i * EARLY_TRANSPARENT_POLYGON_SIZE;
    memcpy(m + LIST, &n, 4);
    memcpy(m + LIST + 4, &base, 4);
    early_polygon(m, p[0], 7, 1, 0, 3, 5.0f);
    early_polygon(m, p[1], 7, 1, 0, 4, 9.0f);
    early_polygon(m, p[2], 6, 1, 1, 3, 20.0f); /* opaque, already batched */
    early_polygon(m, p[3], 7, 0, 0, 3, 30.0f); /* culled */
    early_polygon(m, p[4], 7, 1, 1, 3, 40.0f); /* already prerasterized */
    early_polygon(m, p[5], 8, 1, 0, 3, 50.0f); /* alpha blended: stays in the sort */
    early_polygon(m, p[6], 7, 1, 0, 3, 7.0f);
    early_polygon(m, p[7], 7, 1, 0, 2, 60.0f); /* degenerate */
    d.m = m;
    d.refuse = p[6];
    early_transparent_reset_stats();
    CHECK(early_transparent_pass(m, LIST, early_draw, &d) == 2);
    CHECK(d.count == 3 && d.order[0] == p[1] && d.order[1] == p[6] && d.order[2] == p[0] && !d.flagged);
    CHECK(m[p[0] + EARLY_TRANSPARENT_PRERASTERIZED] && m[p[1] + EARLY_TRANSPARENT_PRERASTERIZED]);
    CHECK(!m[p[6] + EARLY_TRANSPARENT_PRERASTERIZED] && !m[p[3] + EARLY_TRANSPARENT_PRERASTERIZED] &&
          !m[p[5] + EARLY_TRANSPARENT_PRERASTERIZED] && !m[p[7] + EARLY_TRANSPARENT_PRERASTERIZED]);
    CHECK(m[p[0] + EARLY_TRANSPARENT_ACCEPT] && m[p[1] + EARLY_TRANSPARENT_ACCEPT]);
    early_transparent_stats(&st);
    CHECK(st.polygons == N && st.eligible == 3 && st.drawn == 2 && st.refused == 1 && st.largest == N);
    d.count = 0;
    CHECK(!early_transparent_pass(m, LIST, early_draw, &d) && d.count == 1 && d.order[0] == p[6]);
    memset(m + LIST, 0, 4);
    CHECK(!early_transparent_pass(m, LIST, early_draw, &d) && d.count == 1);
    early_transparent_install(early_draw);
    CHECK(polygon_partition_prepass != NULL);
    early_transparent_install(NULL);
    CHECK(!polygon_partition_prepass);
}

enum { GM_BASE = 0x10000000, GM_MESH = 0x40, GM_POLYGONS = 0x100, GM_POINTERS = 0x200, GM_VERTICES = 0x300, GM_POINTS = 0x500,
       GM_SURFACES = 0x580, GM_TEXTURE = 0x5A0, GM_BUMPY = 0x600, GM_RENDER = 0x800, GM_RENDER_VERTICES = 0xA00,
       GM_RENDER_RINGS = 0xE00, GM_SIZE = 0x1000 };
static uint8_t s_mesh_memory[GM_SIZE];

static int read_mesh_memory(void* ctx, uint32_t address, void* out, uint32_t size) {
    (void)ctx;
    if (address < GM_BASE || size > GM_SIZE || address - GM_BASE > GM_SIZE - size) return 0;
    memcpy(out, s_mesh_memory + (address - GM_BASE), size);
    return 1;
}

static void mesh_put(uint32_t at, uint32_t value) { memcpy(s_mesh_memory + at, &value, 4); }
static void mesh_putf(uint32_t at, float value) { memcpy(s_mesh_memory + at, &value, 4); }

static void mesh_polygon(unsigned i, uint32_t corners, uint32_t first, uint32_t surface, uint8_t bits) {
    const uint32_t at = GM_POLYGONS + i * 0x28u;
    mesh_put(at, corners);
    mesh_put(at + 4, GM_BASE + GM_POINTERS + first * 4u);
    mesh_putf(at + 8 + 4, 1.0f);
    mesh_put(at + 0x18, GM_BASE + GM_SURFACES + surface * 4u);
    s_mesh_memory[at + 0x1C] = bits;
    mesh_putf(at + 0x24, 2.0f);
}

/* A quad (curved, transparent texture), a bump-mapped triangle and an occlusion-only triangle over four shared vertices. */
static void mesh_fixture(void) {
    static const float points[4][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
    static const uint32_t rings[10] = { 0, 1, 2, 3, 0, 1, 2, 2, 3, 0 };
    memset(s_mesh_memory, 0, sizeof s_mesh_memory);
    mesh_put(GM_MESH + 0x18, 3), mesh_put(GM_MESH + 0x1C, GM_BASE + GM_POLYGONS);
    mesh_put(GM_MESH + 0x20, 10), mesh_put(GM_MESH + 0x24, GM_BASE + GM_POINTERS);
    mesh_put(GM_MESH + 0x28, 4), mesh_put(GM_MESH + 0x2C, GM_BASE + GM_VERTICES);
    mesh_put(GM_MESH + 0x30, 4), mesh_put(GM_MESH + 0x34, GM_BASE + GM_POINTS);
    mesh_put(GM_MESH + 0x38, 2), mesh_put(GM_MESH + 0x3C, GM_BASE + GM_SURFACES);
    mesh_putf(GM_MESH + 0x54, 1.0f), mesh_putf(GM_MESH + 0x58, 1.0f), mesh_putf(GM_MESH + 0x5C, 0.5f);
    s_mesh_memory[GM_MESH + 0x7C] = 1;
    s_mesh_memory[GM_MESH + 0x7E] = 1;
    memcpy(s_mesh_memory + GM_POINTS, points, sizeof points);
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t v = GM_VERTICES + i * 0x20u;
        mesh_put(v, GM_BASE + GM_POINTS + i * 12u);
        mesh_putf(v + 0xC, 1.0f);
        mesh_putf(v + 0x10, points[i][0] * 0.5f), mesh_putf(v + 0x14, points[i][1] * 0.25f);
        mesh_put(v + 0x18, i), mesh_put(v + 0x1C, i);
    }
    for (unsigned i = 0; i < 10; ++i) mesh_put(GM_POINTERS + i * 4u, GM_BASE + GM_VERTICES + rings[i] * 0x20u);
    mesh_put(GM_SURFACES, GM_BASE + GM_TEXTURE), mesh_put(GM_SURFACES + 4, GM_BASE + GM_BUMPY);
    mesh_put(GM_TEXTURE + 0x28, JPT_ERF_TEXTURE | JPT_ERF_TRANSPARENT);
    mesh_put(GM_BUMPY + 0x28, JPT_ERF_TEXTURE | JPT_ERF_BUMP);
    mesh_polygon(0, 4, 0, 0, JPT_MESH_CURVED);
    mesh_polygon(1, 3, 4, 1, 0);
    mesh_polygon(2, 3, 7, 0, JPT_MESH_OCCLUDE);
}

/* A palm's fronds share their texture with a polygon that repeats it, so the game wraps them all. */
static void test_mesh_address(void) {
    const uint32_t u = GM_VERTICES + 2u * 0x20u + 0x10, v = u + 4u;
    const uint8_t both = JPT_MESH_ONE_TILE_U | JPT_MESH_ONE_TILE_V;
    static const struct {
        float u, v;
        uint8_t axes;
    } cases[] = { { 1.0f, 0.0f, 3 }, { 1.002f, -0.002f, 3 }, { 1.01f, 0.5f, 2 }, { -0.0638f, 1.0f, 2 }, { 0.5f, 4.0f, 1 }, { 2.0f, -1.0f, 0 } };
    static const uint8_t held[4][4] = { { 0, 1, 2, 3 }, { 0, 3, 0, 3 }, { 0, 2, 2, 0 }, { 0, 0, 0, 0 } };
    jpt_mesh_polygon_t p;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        jpt_mesh_t mesh;
        mesh_fixture();
        mesh_putf(u, cases[i].u), mesh_putf(v, cases[i].v);
        CHECK(jpt_mesh_decode(&mesh, jpt_mesh_layout(0), read_mesh_memory, NULL, GM_BASE + GM_MESH, NULL));
        CHECK(mesh.polygons[0].one_tile == cases[i].axes);
        jpt_mesh_free(&mesh);
    }
    memset(&p, 0, sizeof p);
    for (uint8_t axes = 0; axes < 4u; ++axes) {
        p.one_tile = axes;
        for (uint8_t address = 0; address < 4u; ++address)
            CHECK(jpt_mesh_address(&p, address, 1) == held[axes][address] && jpt_mesh_address(&p, address, 0) == address);
    }
    p.one_tile = both;
    CHECK(jpt_mesh_address(&p, 7, 1) == 7);
    mesh_fixture();
}

static void test_mesh_decode(void) {
    const jpt_mesh_layout_t* L = jpt_mesh_layout(0);
    jpt_mesh_t mesh;
    jpt_mesh_review_t review;
    jpt_mesh_cache_t cache;
    jpt_mesh_failure_t why;
    const jpt_mesh_entry_t* e;
    CHECK(L && jpt_mesh_layout(1) && jpt_mesh_layout(2) && !jpt_mesh_layout(3));
    mesh_fixture();
    CHECK(jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_DECODED);
    CHECK(mesh.point_count == 4 && mesh.vertex_count == 4 && mesh.polygon_count == 3 && mesh.surface_count == 2 &&
          mesh.corner_count == 10);
    CHECK(mesh.cacheable && !mesh.always_face && mesh.unlit && mesh.volume_max[2] == 0.5f);
    CHECK(mesh.vertices[2].point == 2 && mesh.vertices[2].uv[0] == 0.5f && mesh.vertices[2].uv[1] == 0.25f &&
          mesh.vertices[2].normal[2] == 1.0f);
    CHECK(mesh.polygons[1].first == 4 && mesh.polygons[1].count == 3 && mesh.polygons[1].surface == 1 &&
          mesh.polygons[0].plane[1] == 1.0f && mesh.polygons[0].area == 2.0f && mesh.polygons[0].bits == JPT_MESH_CURVED);
    CHECK(mesh.corners[7] == 2 && mesh.corners[9] == 0 && mesh.surfaces[1].features == (JPT_ERF_TEXTURE | JPT_ERF_BUMP));
    CHECK(mesh.polygons[0].one_tile == (JPT_MESH_ONE_TILE_U | JPT_MESH_ONE_TILE_V));
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_REJECT_BUMP && review.drawn == 1 && review.skipped == 1 && review.curved == 1 &&
          review.transparent == 1 && review.rejected[JPT_MESH_REJECT_BUMP] == 1);
    mesh.surfaces[1].features = JPT_ERF_TEXTURE;
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_ACCEPTED && review.drawn == 2);
    mesh.surfaces[1].features = JPT_ERF_TEXTURE | JPT_ERF_ALPHA_COLOUR;
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_REJECT_ALPHA);
    mesh.surfaces[1].features = JPT_ERF_TEXTURE | JPT_ERF_SOURCE_WATER;
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_REJECT_WATER && !strcmp(jpt_mesh_verdict_name(JPT_MESH_REJECT_WATER), "water or terrain"));
    mesh.surfaces[1].features = JPT_ERF_TEXTURE;
    mesh.surfaces[1].texture = 0;
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_REJECT_NO_TEXTURE);
    mesh.polygons[1].bits = JPT_MESH_CACHE;
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_REJECT_IMAGE_CACHE);
    mesh.always_face = 1;
    mesh.polygons[1].bits = 0;
    mesh.surfaces[1].texture = mesh.surfaces[0].texture;
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_ACCEPTED && review.drawn == 2);
    jpt_mesh_free(&mesh);
    CHECK(!mesh.points && !mesh.corners);

    mesh_put(GM_VERTICES + 2u * 0x20u + 0x1C, 3);
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && !mesh.points &&
          why == JPT_MESH_FAIL_VERTEX_POINT_INDEX);
    mesh_fixture();
    mesh_put(GM_POLYGONS + 0x28 + 4, GM_BASE + GM_POINTERS + 2);
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_FAIL_POLYGON_RING);
    mesh_fixture();
    mesh_put(GM_POLYGONS + 0x28 * 2, 9);
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_FAIL_POLYGON_RING);
    mesh_fixture();
    mesh_put(GM_POLYGONS + 0x18, GM_BASE + GM_SURFACES + 8u);
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_FAIL_POLYGON_SURFACE);
    mesh_fixture();
    mesh_put(GM_POINTERS + 4u, GM_BASE + GM_VERTICES + 4u * 0x20u);
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_FAIL_CORNER);
    mesh_fixture();
    mesh_put(GM_MESH + 0x30, 0);
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_FAIL_COUNTS);
    mesh_fixture();
    CHECK(!jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH + GM_SIZE, &why) && why == JPT_MESH_FAIL_HEADER);
    CHECK(!strcmp(jpt_mesh_failure_name(JPT_MESH_FAIL_CORNER), "corner outside the vertices"));
    mesh_fixture();
    mesh_putf(GM_POLYGONS + 0x28 + 8, NAN);
    CHECK(jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_DECODED &&
          (mesh.polygons[1].bits & JPT_MESH_DEGENERATE) && mesh.polygons[1].plane[0] == 0.0f && mesh.polygons[1].area == 2.0f);
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict == JPT_MESH_REJECT_NO_PLANE && review.skipped == 1 && review.drawn == 1 &&
          review.rejected[JPT_MESH_REJECT_NO_PLANE] == 1 && !strcmp(jpt_mesh_verdict_name(JPT_MESH_REJECT_NO_PLANE), "polygon without a finite plane"));
    jpt_mesh_free(&mesh);
    mesh_fixture();
    mesh_putf(GM_POLYGONS + 0x24, NAN);
    CHECK(jpt_mesh_decode(&mesh, L, read_mesh_memory, NULL, GM_BASE + GM_MESH, &why) && why == JPT_MESH_DECODED &&
          !(mesh.polygons[0].bits & JPT_MESH_DEGENERATE) && (mesh.polygons[0].bits & JPT_MESH_NO_AREA) &&
          mesh.polygons[0].plane[1] == 1.0f && mesh.polygons[0].area == 0.0f);
    jpt_mesh_review(&mesh, &review);
    CHECK(review.verdict != JPT_MESH_REJECT_NO_PLANE && review.no_area == 1 && !review.rejected[JPT_MESH_REJECT_NO_PLANE]);
    jpt_mesh_free(&mesh);
    mesh_fixture();

    memset(&cache, 0, sizeof cache);
    e = jpt_mesh_cache_get(&cache, 1, L, read_mesh_memory, NULL, GM_BASE + GM_MESH);
    CHECK(e && e->decoded && e->review.verdict == JPT_MESH_REJECT_BUMP && cache.decodes == 1 && cache.used == 1);
    e = jpt_mesh_cache_get(&cache, 1, L, read_mesh_memory, NULL, GM_BASE + GM_MESH);
    CHECK(e && cache.decodes == 1);
    mesh_put(GM_BUMPY + 0x28, JPT_ERF_TEXTURE);
    mesh_put(GM_MESH + 0x18, 2);
    e = jpt_mesh_cache_get(&cache, 1, L, read_mesh_memory, NULL, GM_BASE + GM_MESH);
    CHECK(e && e->review.verdict == JPT_MESH_ACCEPTED && e->review.drawn == 2 && cache.decodes == 2 && cache.refreshes == 1);
    e = jpt_mesh_cache_get(&cache, 2, L, read_mesh_memory, NULL, GM_BASE + GM_MESH);
    CHECK(e && cache.decodes == 3 && cache.used == 1 && cache.world == 2);
    mesh_put(GM_VERTICES + 0x1C, 2);
    e = jpt_mesh_cache_get(&cache, 3, L, read_mesh_memory, NULL, GM_BASE + GM_MESH);
    CHECK(e && !e->decoded && e->review.verdict == JPT_MESH_REJECT_DECODE && cache.failures == 1 &&
          e->failure == JPT_MESH_FAIL_VERTEX_POINT_INDEX && cache.failed[JPT_MESH_FAIL_VERTEX_POINT_INDEX] == 1);
    CHECK(!jpt_mesh_cache_get(&cache, 3, L, read_mesh_memory, NULL, GM_BASE + GM_SIZE * 2));
    for (uint32_t i = 0; i < 700; ++i) jpt_mesh_cache_get(&cache, 3, L, read_mesh_memory, NULL, GM_BASE + 1u + i);
    CHECK(cache.capacity >= 2048 && cache.used <= cache.capacity / 2u);
    jpt_mesh_cache_clear(&cache);
    CHECK(!cache.slots && !cache.used);
}

static void render_polygon(unsigned i, const unsigned* vertices, unsigned count, uint32_t texture, uint32_t features, float face) {
    const uint32_t at = GM_RENDER + i * 0x7Cu;
    mesh_put(at, count);
    mesh_put(at + 4, GM_BASE + GM_RENDER_RINGS + i * 0x40u);
    mesh_put(at + 8, features);
    mesh_put(at + 0xC, texture);
    mesh_putf(at + 0x10, face);
    for (unsigned k = 0; k < count; ++k) mesh_put(GM_RENDER_RINGS + i * 0x40u + k * 4u, GM_BASE + GM_RENDER_VERTICES + vertices[k] * 0x28u);
}

/* A render vertex for mesh vertex `v` seen through a camera 10 m behind the mesh. */
static void render_vertex(unsigned slot, unsigned v, float intensity, float offset) {
    const uint32_t at = GM_RENDER_VERTICES + slot * 0x28u;
    float point[3];
    memcpy(point, s_mesh_memory + GM_POINTS + v * 12u, sizeof point);
    mesh_putf(at, point[0] + offset), mesh_putf(at + 4, point[1] + 10.0f), mesh_putf(at + 8, point[2]);
    mesh_putf(at + 0x18, intensity);
    memcpy(s_mesh_memory + at + 0x1C, s_mesh_memory + GM_VERTICES + v * 0x20u + 0x10, 8);
}

typedef struct {
    uint32_t calls, polygon, corner;
    float base;
} light_probe_t;

static float probe_light(void* ctx, uint32_t polygon, uint32_t corner) {
    light_probe_t* p = (light_probe_t*)ctx;
    p->calls++, p->polygon = polygon, p->corner = corner;
    return corner == UINT32_MAX ? p->base : p->base + 0.1f * (float)corner;
}

/* Polygon 0 is lit and shares polygon 1's surface; polygon 1 (corners 4..6) is not lit. */
static void reset_unlit(jpt_mesh_lighting_t* l, uint32_t features) {
    l->lit[1] = 0;
    l->lit_polygons = 1;
    memset(l->seen + 4, 0, 3);
    l->features[0] = features;
}

/* No polygon of the surface lit by the game: the features and address mode come from the texture, as CRenderShape takes
 * them. Polygon 0 is curved, polygon 1 flat, both on one surface. */
static void test_mesh_lighting_derived(jpt_mesh_lighting_t* l, jpt_mesh_t* mesh) {
    const uint32_t s = mesh->polygons[1].surface, features = mesh->surfaces[s].features;
    const uint8_t bits = mesh->polygons[1].bits, unlit = mesh->unlit;
    jpt_mesh_light_scene_t scene = { JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE | JPT_ERF_TEXTURE, 0 };
    light_probe_t probe = { 0, 0, 0, 0.4f };
    uint32_t asked = 0;
    mesh->surfaces[s].features = JPT_ERF_TEXTURE | JPT_ERF_TRANSPARENT | JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE | JPT_ERF_TILE_U;
    mesh->polygons[1].bits = 0;
    mesh->unlit = 0;
    reset_unlit(l, 0);
    l->lit[0] = 0, l->lit_polygons = 0;
    memset(l->seen, 0, 7);
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 64, &asked) == 0 && !probe.calls);
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, &scene, 64, &asked) == 2 && asked == 5 && probe.calls == 5 &&
          l->features[0] == (JPT_ERF_TEXTURE | JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE) &&
          l->features[1] == (JPT_ERF_TEXTURE | JPT_RENDER_LIGHT) && l->address[0] == 2 && l->address[1] == 2 &&
          fabsf(l->light[3] - 0.7f) < 1e-6f && l->light[5] == 0.4f && l->lit_polygons == 2);
    reset_unlit(l, 0);
    l->lit[0] = 0, l->lit_polygons = 0;
    memset(l->seen, 0, 7);
    scene.positional = 1;
    mesh->surfaces[s].features |= JPT_ERF_TILE_UV;
    probe.calls = 0;
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, &scene, 64, &asked) == 2 && asked == 7 &&
          (l->features[1] & JPT_RENDER_LIGHT_SHADE) && l->address[1] == 1);
    reset_unlit(l, 0);
    l->lit[0] = 0, l->lit_polygons = 0;
    memset(l->seen, 0, 7);
    mesh->unlit = 1;
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, &scene, 64, &asked) == 0);
    scene.state = JPT_ERF_TEXTURE;
    mesh->unlit = 0;
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, &scene, 64, &asked) == 0);
    mesh->surfaces[s].features = features;
    mesh->polygons[1].bits = bits;
    mesh->unlit = unlit;
    memset(l->seen, 1, 4);
    l->lit[0] = 1, l->lit_polygons = 1;
}

static void test_mesh_lighting_compute(jpt_mesh_lighting_t* l, jpt_mesh_t* mesh) {
    light_probe_t probe = { 0, 0, 0, 0.6f };
    uint32_t asked = 99;
    reset_unlit(l, JPT_RENDER_LIGHT);
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 64, &asked) == 1 && asked == 1 && probe.calls == 1 &&
          probe.polygon == 1 && probe.corner == UINT32_MAX && l->lit[1] && l->lit_polygons == 2 &&
          l->features[1] == JPT_RENDER_LIGHT && l->address[1] == 2 && l->light[4] == 0.6f && l->light[6] == 0.6f && l->seen[5]);
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 64, &asked) == 0 && asked == 0 && probe.calls == 1);

    reset_unlit(l, JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE);
    l->seen[5] = 1, l->light[5] = 0.9f;
    probe = (light_probe_t){ 0, 0, 0, 0.2f };
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 64, &asked) == 1 && asked == 3 && probe.calls == 2 &&
          fabsf(l->light[4] - 0.2f) < 1e-6f && l->light[5] == 0.9f && fabsf(l->light[6] - 0.4f) < 1e-6f);

    reset_unlit(l, JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE);
    probe = (light_probe_t){ 0, 0, 0, -1.0f };
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 64, &asked) == 0 && !l->lit[1] && l->lit_polygons == 1);
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 0, &asked) == 0 && asked == 0);

    reset_unlit(l, 0);
    l->light[0] = 0.35f;
    probe.calls = 0;
    CHECK(jpt_mesh_lighting_compute(l, mesh, probe_light, &probe, NULL, 64, NULL) == 1 && !probe.calls && l->light[5] == 0.35f &&
          l->features[1] == 0);
    CHECK(!jpt_mesh_lighting_varies(l, mesh));
    CHECK(jpt_mesh_lighting_relight(l, mesh, probe_light, &probe, 64, &asked) == 1 && asked == 0 && !probe.calls);

    /* A mesh turned to face the camera: every lit polygon lit by the scene is lit again, seen corners included. */
    l->features[0] = JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE;
    l->features[1] = JPT_RENDER_LIGHT;
    CHECK(jpt_mesh_lighting_varies(l, mesh));
    probe = (light_probe_t){ 0, 0, 0, 0.5f };
    CHECK(jpt_mesh_lighting_relight(l, mesh, probe_light, &probe, 64, &asked) == 1 && asked == 5 && probe.calls == 5 &&
          fabsf(l->light[3] - 0.8f) < 1e-6f && l->light[4] == 0.5f && l->light[6] == 0.5f && l->lit_polygons == 2);
    CHECK(!jpt_mesh_lighting_relight(l, mesh, probe_light, &probe, 4, &asked) && asked == 4);
    probe.base = -1.0f;
    CHECK(!jpt_mesh_lighting_relight(l, mesh, probe_light, &probe, 64, &asked) && l->lit[0] && l->lit[1]);
    test_mesh_lighting_derived(l, mesh);
    reset_unlit(l, JPT_RENDER_LIGHT);
}

static void test_mesh_lighting(void) {
    static const float camera[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 10, 0 };
    static const unsigned quad[4] = { 0, 1, 2, 3 }, clipped[4] = { 4, 1, 2, 3 }, triangle[3] = { 5, 6, 7 };
    const jpt_render_layout_t* R = jpt_render_layout(0);
    jpt_mesh_t mesh;
    jpt_mesh_lightings_t table;
    jpt_mesh_lighting_t* l;
    jpt_mesh_capture_t c;
    uint32_t moves;
    CHECK(R && jpt_render_layout(2) && !jpt_render_layout(3));
    mesh_fixture();
    CHECK(jpt_mesh_decode(&mesh, jpt_mesh_layout(0), read_mesh_memory, NULL, GM_BASE + GM_MESH, NULL));
    for (unsigned v = 0; v < 4; ++v) render_vertex(v, v, 0.1f * (float)(v + 1u), 0.0f);
    render_vertex(4, 0, 0.5f, 0.25f);
    render_vertex(5, 0, -1.0f, 0.0f), render_vertex(6, 1, -1.0f, 0.0f), render_vertex(7, 2, -1.0f, 0.0f);
    render_polygon(0, quad, 4, GM_BASE + GM_TEXTURE, JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE, 0.0f);
    render_polygon(1, clipped, 4, GM_BASE + GM_TEXTURE, JPT_RENDER_LIGHT | JPT_RENDER_LIGHT_SHADE, 0.0f);
    render_polygon(2, triangle, 3, GM_BASE + GM_BUMPY, JPT_RENDER_LIGHT, 0.75f);
    mesh_put(GM_RENDER + 0x78, 1);

    memset(&table, 0, sizeof table);
    l = jpt_mesh_lighting_get(&table, 1, 0x1234, &mesh);
    CHECK(l && l->drawable_polygons == 2 && !jpt_mesh_lighting_complete(l) && jpt_mesh_lighting_get(&table, 1, 0x1234, &mesh) == l);
    c = jpt_mesh_capture_lighting(l, &mesh, camera, R, read_mesh_memory, NULL, GM_BASE + GM_RENDER, 0, 3);
    CHECK(c.matched == 2 && c.unmatched == 1 && l->lit_polygons == 2 && jpt_mesh_lighting_complete(l));
    CHECK(fabsf(l->light[0] - 0.1f) < 1e-6f && fabsf(l->light[3] - 0.4f) < 1e-6f && l->light[4] == 0.75f && l->light[6] == 0.75f);
    CHECK(l->features[1] == JPT_RENDER_LIGHT && l->lit[0] && l->lit[1] && !l->lit[2]);
    CHECK(l->address[0] == 1 && l->address[1] == 0 && !l->game_frame);

    l = jpt_mesh_lighting_get(&table, 1, 0x5678, &mesh);
    render_vertex(2, 2, -1.0f, 0.0f);
    c = jpt_mesh_capture_lighting(l, &mesh, camera, R, read_mesh_memory, NULL, GM_BASE + GM_RENDER, 0, 1);
    CHECK(l && c.matched == 1 && !l->lit_polygons && l->seen[0] && l->seen[1] && !l->seen[2] && l->seen[3]);
    c = jpt_mesh_capture_lighting(l, &mesh, camera, R, read_mesh_memory, NULL, GM_BASE + GM_RENDER, 2, 3);
    CHECK(c.matched == 1 && l->lit_polygons == 1 && !jpt_mesh_lighting_complete(l));
    c = jpt_mesh_capture_lighting(l, &mesh, camera, R, read_mesh_memory, NULL, GM_BASE + GM_RENDER, 1, 2);
    CHECK(c.matched == 1 && l->lit_polygons == 1 && !l->seen[2]);
    render_vertex(2, 2, 0.3f, 0.0f);
    l->colour_ok[2] = 1;
    c = jpt_mesh_capture_lighting(l, &mesh, camera, R, read_mesh_memory, NULL, GM_BASE + GM_RENDER, 1, 2);
    CHECK(c.matched == 1 && l->lit_polygons == 2 && jpt_mesh_lighting_complete(l) && fabsf(l->light[2] - 0.3f) < 1e-6f &&
          !l->colour_ok[2]);
    render_vertex(2, 2, -1.0f, 0.0f);
    c = jpt_mesh_capture_lighting(l, &mesh, camera, R, read_mesh_memory, NULL, GM_BASE + GM_SIZE * 4u, 0, 2);
    CHECK(c.matched == 0 && c.unmatched == 2);
    CHECK(table.used == 2);
    moves = table.moves;
    for (uint32_t i = 0; i < 600; ++i) CHECK(jpt_mesh_lighting_get(&table, 1, 0x10000u + i * 4u, &mesh) != NULL);
    CHECK(table.moves > moves && table.used == 602 && table.capacity >= 2048 && jpt_mesh_lighting_get(&table, 1, 0x1234, &mesh)->lit_polygons == 2);
    l = jpt_mesh_lighting_get(&table, 2, 0x1234, &mesh);
    CHECK(l && !l->lit_polygons && table.used == 1 && table.world == 2);
    {
        /* A movable instance's light is kept for a centimetre or a tenth of a degree, then lit again for the new pose. */
        float pose[8] = { 10.0f, 20.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
        const float bad[8] = { 10.0f, 20.0f, 1.0f, NAN, 0.0f, 0.0f, 0.0f, 1.0f };
        CHECK(!l->posed && !jpt_mesh_lighting_moved(l, pose) && !jpt_mesh_lighting_moved(l, NULL));
        jpt_mesh_lighting_set_pose(l, bad);
        CHECK(!l->posed);
        jpt_mesh_lighting_set_pose(l, pose);
        CHECK(l->posed && !jpt_mesh_lighting_moved(l, pose));
        pose[0] += 0.009f;
        pose[4] += 0.0009f;
        CHECK(!jpt_mesh_lighting_moved(l, pose));
        pose[1] += 0.02f;
        CHECK(jpt_mesh_lighting_moved(l, pose));
        pose[1] -= 0.02f;
        pose[5] += 0.002f;
        CHECK(jpt_mesh_lighting_moved(l, pose));
        pose[5] -= 0.002f;
        pose[7] = NAN;
        CHECK(jpt_mesh_lighting_moved(l, pose));
        l->posed = 0;
    }
    {
        /* A shaded polygon takes its light from the same vertices of a lit shaded polygon of its surface; a flat one waits. */
        const uint32_t surface = mesh.polygons[1].surface;
        mesh.polygons[1].surface = mesh.polygons[0].surface;
        l->lit[0] = 1;
        l->lit_polygons = 1;
        l->features[0] = JPT_RENDER_LIGHT_SHADE | JPT_RENDER_LIGHT;
        l->address[0] = 2;
        for (uint32_t k = 0; k < 4; ++k) {
            l->light[k] = 0.1f * (float)(k + 1u);
            l->seen[k] = 1;
        }
        jpt_mesh_lighting_share(l, &mesh);
        CHECK(l->lit[1] && l->lit_polygons == 2 && l->features[1] == l->features[0] && l->address[1] == 2 && !l->lit[2] &&
              fabsf(l->light[4] - 0.1f) < 1e-6f && fabsf(l->light[6] - 0.3f) < 1e-6f && l->seen[5]);
        l->lit[1] = 0;
        l->lit_polygons = 1;
        memset(l->seen + 4, 0, 3);
        l->features[0] = JPT_RENDER_LIGHT;
        jpt_mesh_lighting_share(l, &mesh);
        CHECK(!l->lit[1] && l->lit_polygons == 1 && !l->seen[4]);
        test_mesh_lighting_compute(l, &mesh);
        mesh.polygons[1].surface = surface;
    }
    jpt_mesh_lightings_clear(&table);
    CHECK(!table.slots && !table.used);
    jpt_mesh_free(&mesh);
}

/* What the host's mesh drawing decides from: the eye in the object's space, the polygons facing it and their projection. */
static void test_mesh_host_path(void) {
    static const float moved[12] = { 2, 0, 0, 0, 0, 1, 0, -1, 0, 1, 2, 3 };
    static const float ahead[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0.5f, 0 };
    static const float flat[12] = { 1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0 };
    jpt_mesh_camera_t camera = { { 100.0f, -100.0f }, { 320.0f, 240.0f }, 0.01f, 2.0f, 0.5f };
    jpt_mesh_screen_t screen[4];
    jpt_mesh_lightings_t table;
    jpt_mesh_lighting_t* l;
    jpt_mesh_t mesh;
    mesh_draw_stats_t stats;
    float eye[3];
    uint32_t visible[3], unlit;
    CHECK(jpt_mesh_eye(moved, eye) && fabsf(eye[0] + 0.5f) < 1e-6f && fabsf(eye[1] + 3.0f) < 1e-6f && fabsf(eye[2] - 2.0f) < 1e-6f);
    CHECK(!jpt_mesh_eye(flat, eye));
    mesh_fixture();
    CHECK(jpt_mesh_decode(&mesh, jpt_mesh_layout(0), read_mesh_memory, NULL, GM_BASE + GM_MESH, NULL));
    memset(&table, 0, sizeof table);
    l = jpt_mesh_lighting_get(&table, 1, 0x1234, &mesh);
    CHECK(l && jpt_mesh_eye(ahead, eye) && eye[1] == -0.5f);
    {
        /* Growing the table moves the records but not their arrays, so a queue can follow them by key. */
        const float* light = l->light;
        const uint32_t moves = table.moves;
        CHECK(jpt_mesh_lighting_find(&table, 0x1234, mesh.mesh) == l && !jpt_mesh_lighting_find(&table, 0x9999, mesh.mesh));
        for (uint32_t k = 1; k <= 600; ++k) CHECK(jpt_mesh_lighting_get(&table, 1, 0x10000u + 4u * k, &mesh) != NULL);
        l = jpt_mesh_lighting_find(&table, 0x1234, mesh.mesh);
        CHECK(table.moves != moves && l && l->light == light && table.capacity >= 2048u);
    }
    mesh.polygons[0].plane[1] = -1.0f;
    mesh.polygons[1].plane[1] = 1.0f;
    CHECK(jpt_mesh_visible(&mesh, l, eye, NULL, NULL, visible, &unlit) == 0 && unlit == 1);
    l->lit[0] = 1;
    CHECK(jpt_mesh_visible(&mesh, l, eye, NULL, NULL, visible, &unlit) == 1 && visible[0] == 0 && unlit == 0);
    mesh.polygons[0].plane[3] = -0.5f + JPT_MESH_PLANE_THICKNESS * 0.5f;
    CHECK(jpt_mesh_visible(&mesh, l, eye, NULL, NULL, visible, &unlit) == 0 && unlit == 0);
    CHECK(jpt_mesh_project(&mesh, ahead, &camera, screen));
    CHECK(screen[0].x == 320.0f && screen[0].y == 240.0f && screen[0].rhw == 1.0f && screen[0].depth == 0.5f);
    CHECK(screen[1].x == 520.0f && fabsf(screen[3].depth - 1.5f) < 1e-6f && fabsf(screen[3].rhw - 0.5f / 1.5f) < 1e-6f);
    mesh.polygons[0].plane[3] = 0.0f;
    camera.near_clip = 0.6f;
    CHECK(jpt_mesh_project(&mesh, ahead, &camera, screen) && screen[0].rhw == 0.0f && screen[0].depth == 0.5f && screen[2].rhw > 0.0f);
    l->lit[0] = 0;
    CHECK(jpt_mesh_visible(&mesh, l, eye, screen, &camera, visible, &unlit) == 0 && unlit == 1);
    camera.near_clip = 2.0f;
    CHECK(!jpt_mesh_project(&mesh, ahead, &camera, screen));
    CHECK(jpt_mesh_visible(&mesh, l, eye, screen, &camera, visible, &unlit) == 0 && unlit == 0);
    camera.near_clip = 0.01f;
    l->lit[0] = 1;
    CHECK(jpt_mesh_project(&mesh, ahead, &camera, screen));
    CHECK(jpt_mesh_visible(&mesh, l, eye, screen, &camera, visible, &unlit) == 1 && visible[0] == 0 && unlit == 0);
    {
        /* The GPU path's contract with vs_mesh: its rows give the camera space the projection used, and the plane test
         * keeps the polygons jpt_mesh_visible keeps. */
        jpt_mesh_gpu_vertex_t* corners = (jpt_mesh_gpu_vertex_t*)calloc(mesh.corner_count, sizeof *corners);
        float rows[3][4];
        CHECK(corners != NULL);
        mesh_draw_gpu_rows(ahead, rows);
        mesh_draw_gpu_corners(&mesh, corners);
        for (uint32_t c = 0; corners && c < mesh.corner_count; ++c) {
            const jpt_mesh_gpu_vertex_t* v = &corners[c];
            const jpt_mesh_screen_t* q = &screen[mesh.vertices[mesh.corners[c]].point];
            const float x = rows[0][0] * v->x + rows[0][1] * v->y + rows[0][2] * v->z + rows[0][3];
            const float y = rows[1][0] * v->x + rows[1][1] * v->y + rows[1][2] * v->z + rows[1][3];
            const float z = rows[2][0] * v->x + rows[2][1] * v->y + rows[2][2] * v->z + rows[2][3];
            CHECK(v->corner == c && fabsf(x - q->cx) < 1e-6f && fabsf(y - q->depth) < 1e-6f && fabsf(z - q->cz) < 1e-6f);
            CHECK(fabsf(x * camera.scale[0] / y + camera.origin[0] - q->x) < 1e-3f && fabsf(camera.inv_z / y - q->rhw) < 1e-6f);
        }
        for (uint32_t j = 0; corners && j < mesh.polygon_count; ++j) {
            const float* plane = corners[mesh.polygons[j].first].plane;
            const int faces = plane[0] * eye[0] + plane[1] * eye[1] + plane[2] * eye[2] + plane[3] - JPT_MESH_PLANE_THICKNESS > 0.0f;
            CHECK(faces == (j == 0));
        }
        free(corners);
    }
    for (unsigned i = 0; i < 4; ++i) screen[i].x = 100.0f;
    l->lit[0] = 0;
    CHECK(jpt_mesh_visible(&mesh, l, eye, screen, &camera, visible, &unlit) == 0 && unlit == 0);
    CHECK(jpt_mesh_visible(&mesh, l, eye, NULL, NULL, visible, &unlit) == 0 && unlit == 1);
    {
        const jpt_mesh_screen_t points[2] = { { 10.5f, 20.2f, 1.0f, 0.5f, 0.0f, 0.0f }, { 30.1f, 5.9f, 1.0f, 1.5f, 0.0f, 0.0f } };
        const jpt_mesh_rect_t behind = { 0, 0, 12, 12, 1.0f, 2.0f }, in_front = { 0, 0, 12, 12, 0.1f, 0.4f };
        const jpt_mesh_rect_t aside = { 35, 10, 45, 15, 1.0f, 2.0f };
        jpt_mesh_rect_t box;
        jpt_mesh_screen_rect(points, 2, 0.6f, &box);
        CHECK(box.x0 < -1000000 && box.x1 > 1000000 && box.near_depth == 0.6f && jpt_mesh_rects_hit(&aside, 1, &box, 0));
        jpt_mesh_screen_rect(points, 2, 0.1f, &box);
        CHECK(box.x0 == 10 && box.y0 == 5 && box.x1 == 31 && box.y1 == 21 && box.near_depth == 0.5f && box.far_depth == 1.5f);
        CHECK(jpt_mesh_rects_hit(&behind, 1, &box, 0) && !jpt_mesh_rects_hit(&in_front, 1, &box, 0));
        CHECK(!jpt_mesh_rects_hit(&aside, 1, &box, 0) && jpt_mesh_rects_hit(&aside, 1, &box, 5) && !jpt_mesh_rects_hit(NULL, 0, &box, 5));
        {
            /* Wholly behind the box: drawn after it, the box is right; reaching into its depth: only the sort orders them. */
            const jpt_mesh_rect_t far_away[3] = { { 0, 0, 12, 12, 1.5f, 3.0f }, { 20, 8, 40, 30, 2.0f, 2.5f }, { 0, 0, 12, 12, 0.1f, 0.4f } };
            const jpt_mesh_rect_t mixed[2] = { { 0, 0, 12, 12, 1.5f, 3.0f }, { 0, 0, 12, 12, 1.0f, 2.0f } };
            uint32_t behind_count = 99;
            CHECK(jpt_mesh_rect_behind(&far_away[0], &box, 0) && !jpt_mesh_rect_behind(&behind, &box, 0) &&
                  !jpt_mesh_rect_behind(&in_front, &box, 0) && !jpt_mesh_rect_behind(&aside, &box, 0));
            CHECK(jpt_mesh_rects_relation(far_away, 3, &box, 0, &behind_count) == JPT_MESH_SOFTWARE_BEHIND && behind_count == 2);
            CHECK(jpt_mesh_rects_relation(&in_front, 1, &box, 0, &behind_count) == JPT_MESH_SOFTWARE_CLEAR && !behind_count);
            CHECK(jpt_mesh_rects_relation(mixed, 2, &box, 0, NULL) == JPT_MESH_SOFTWARE_CROSSING);
            /* None noted, as when the renderer tests them against the scene's depth: no mesh is refused or held back. */
            CHECK(jpt_mesh_rects_relation(mixed, 0, &box, 5, &behind_count) == JPT_MESH_SOFTWARE_CLEAR && !behind_count);
            CHECK(jpt_mesh_rects_relation(&aside, 1, &box, 0, NULL) == JPT_MESH_SOFTWARE_CLEAR &&
                  jpt_mesh_rects_relation(&aside, 1, &box, 5, NULL) == JPT_MESH_SOFTWARE_CROSSING);
            {
                /* Two instances waiting: the box for both polygons, the other, far to the right, for one it alone meets. */
                const jpt_mesh_rect_t waiting[2] = { box, { 30, 10, 50, 28, 0.2f, 1.0f } };
                uint32_t pending[2] = { 2, 1 }, ready[2] = { 9, 9 };
                CHECK(jpt_mesh_late_count_off(&far_away[2], waiting, 2, pending, ready) == 0 && pending[0] == 2 && pending[1] == 1);
                CHECK(jpt_mesh_late_count_off(&far_away[0], waiting, 2, pending, ready) == 0 && pending[0] == 1 && pending[1] == 1);
                CHECK(jpt_mesh_late_count_off(&far_away[1], waiting, 2, pending, ready) == 2 && ready[0] == 0 && ready[1] == 1 &&
                      !pending[0] && !pending[1]);
                CHECK(jpt_mesh_late_count_off(&far_away[1], waiting, 2, pending, ready) == 0);
            }
            {
                /* A large instance's depth range meets every software polygon near it: its own polygons decide. A is
                 * near, B far; s1 lies behind A, s2 in front of B, s3 crosses A, s4 meets neither, s5 is in front of B
                 * and nearer than s1. */
                const jpt_mesh_rect_t whole = { 0, 0, 100, 100, 1.0f, 10.0f };
                const jpt_mesh_rect_t polys[2] = { { 0, 0, 40, 40, 1.0f, 2.0f }, { 60, 60, 100, 100, 8.0f, 10.0f } };
                const jpt_mesh_rect_t s1 = { 10, 10, 20, 20, 3.0f, 4.0f }, s2 = { 70, 70, 80, 80, 5.0f, 6.0f };
                const jpt_mesh_rect_t s3 = { 10, 10, 20, 20, 1.5f, 3.0f }, s4 = { 45, 45, 55, 55, 3.0f, 4.0f };
                const jpt_mesh_rect_t s5 = { 70, 70, 80, 80, 2.0f, 2.5f };
                const jpt_mesh_rect_t behind_front[2] = { s1, s2 }, behind_nearer[3] = { s1, s5, s4 };
                jpt_mesh_rect_t wait;
                uint32_t pending[1] = { 0 }, ready[1];
                CHECK(jpt_mesh_rects_relation(&s1, 1, &whole, 0, NULL) == JPT_MESH_SOFTWARE_CROSSING);
                CHECK(jpt_mesh_polygons_relation(&s1, 1, &whole, polys, 2, 0, &wait) == JPT_MESH_SOFTWARE_BEHIND &&
                      wait.far_depth == 3.0f && wait.near_depth == 1.0f && wait.x1 == 100);
                CHECK(jpt_mesh_polygons_relation(&s1, 1, &whole, NULL, 0, 0, &wait) == JPT_MESH_SOFTWARE_CROSSING &&
                      wait.far_depth == 10.0f);
                CHECK(jpt_mesh_polygons_relation(&s2, 1, &whole, polys, 2, 0, NULL) == JPT_MESH_SOFTWARE_CLEAR);
                CHECK(jpt_mesh_polygons_relation(behind_front, 2, &whole, polys, 2, 0, NULL) == JPT_MESH_SOFTWARE_CROSSING);
                CHECK(jpt_mesh_polygons_relation(&s3, 1, &whole, polys, 2, 0, NULL) == JPT_MESH_SOFTWARE_CROSSING);
                CHECK(jpt_mesh_polygons_relation(&s4, 1, &whole, polys, 2, 0, NULL) == JPT_MESH_SOFTWARE_CLEAR);
                CHECK(jpt_mesh_polygons_relation(&s4, 1, &whole, polys, 2, 6, NULL) == JPT_MESH_SOFTWARE_CROSSING);
                CHECK(jpt_mesh_polygons_relation(behind_nearer, 3, &whole, polys, 2, 0, &wait) == JPT_MESH_SOFTWARE_BEHIND &&
                      wait.far_depth == 3.0f);
                /* Counted off against the wait rectangle: s1 and s4 (harmless, it meets no polygon), never s5 in front. */
                for (unsigned j = 0; j < 3; ++j) pending[0] += (uint32_t)jpt_mesh_rect_behind(&behind_nearer[j], &wait, 0);
                CHECK(pending[0] == 2 && jpt_mesh_late_count_off(&s5, &wait, 1, pending, ready) == 0 && pending[0] == 2 &&
                      jpt_mesh_late_count_off(&s1, &wait, 1, pending, ready) == 0 &&
                      jpt_mesh_late_count_off(&s4, &wait, 1, pending, ready) == 1 && ready[0] == 0);
            }
        }
    }
    {
        /* SetMipLevel's choice: a 10 px square showing a quarter of a 256 px texture wants its smallest level; nearer,
         * finer ones; a corner past the near plane, the finest. */
        float points[4][3] = { { 0 } };
        jpt_mesh_vertex_t vertices[4] = { { { 0 }, { 0.0f, 0.0f }, 0 }, { { 0 }, { 0.5f, 0.0f }, 1 },
                                          { { 0 }, { 0.5f, 0.5f }, 2 }, { { 0 }, { 0.0f, 0.5f }, 3 } };
        jpt_mesh_polygon_t polygon = { { 0 }, 0.0f, 0, 4, 0, 0, 0, 0 };
        uint16_t corners[4] = { 0, 1, 2, 3 };
        jpt_mesh_t square = { 0 };
        jpt_mesh_screen_t at[4] = { { 0, 0, 1, 1, 0, 0 }, { 10, 0, 1, 1, 0, 0 }, { 10, 10, 1, 1, 0, 0 }, { 0, 10, 1, 1, 0, 0 } };
        const float texels[4] = { 65536.0f, 16384.0f, 4096.0f, 1024.0f };
        jpt_mesh_mip_rule_t rule = { 1.44f, 20.0f, 0 };
        float area, uv;
        square.points = points;
        square.vertices = vertices;
        square.polygons = &polygon;
        square.corners = corners;
        square.point_count = square.vertex_count = square.corner_count = 4;
        square.polygon_count = 1;
        jpt_mesh_polygon_areas(&square, 0, at, 0.5f, &area, &uv);
        CHECK(area == 100.0f && uv == 0.25f);
        CHECK(jpt_mesh_mip_level(&rule, texels, 4, area, uv) == 3 && jpt_mesh_mip_level(&rule, texels, 4, 10000.0f, uv) == 1);
        CHECK(jpt_mesh_mip_level(&rule, texels, 4, 100000.0f, uv) == 0 && jpt_mesh_mip_level(&rule, texels, 1, 100000.0f, uv) == 0);
        CHECK(jpt_mesh_mip_level(&rule, texels, 4, 20.0f, 0.0f) == 3 && jpt_mesh_mip_level(&rule, texels, 4, NAN, uv) == 3);
        rule.use = 2;
        CHECK(jpt_mesh_mip_level(&rule, texels, 4, 100000.0f, uv) == 1);
        rule.use = 1;
        CHECK(jpt_mesh_mip_level(&rule, texels, 4, 100000.0f, uv) == 3);
        rule.use = 0;
        at[2].depth = 0.1f;
        jpt_mesh_polygon_areas(&square, 0, at, 0.5f, &area, &uv);
        CHECK(isinf(area) && jpt_mesh_mip_level(&rule, texels, 4, area, uv) == 0);
        CHECK(l->mip_asked == JPT_MESH_MIP_NONE && !strcmp(mesh_draw_outcome_name(MESH_DRAW_FINER), "texture level loaded by the game"));
        {
            /* One draw by the game may not bring the level (read from disk behind the frame): it is asked for again,
             * ever less often, at once for a finer one, and from the start once nothing is missing. */
            unsigned asks = 0;
            uint32_t last = 0, gap = 0;
            CHECK(!jpt_mesh_mip_ask(l, JPT_MESH_MIP_NONE, 100) && jpt_mesh_mip_ask(l, 2, 100) && !jpt_mesh_mip_ask(l, 2, 107) &&
                  jpt_mesh_mip_ask(l, 2, 108) && !jpt_mesh_mip_ask(l, 2, 123) && jpt_mesh_mip_ask(l, 1, 110) &&
                  !jpt_mesh_mip_ask(l, 2, 117) && jpt_mesh_mip_ask(l, 2, 118));
            CHECK(!jpt_mesh_mip_ask(l, JPT_MESH_MIP_NONE, 119) && l->mip_asked == JPT_MESH_MIP_NONE && jpt_mesh_mip_ask(l, 2, 120));
            for (uint32_t f = 121; f < 2120; ++f) {
                if (!jpt_mesh_mip_ask(l, 2, f)) continue;
                asks++;
                gap = f - last;
                last = f;
            }
            CHECK(asks == 18 && gap == JPT_MESH_MIP_WAIT_MOST);
            CHECK(!jpt_mesh_mip_ask(l, JPT_MESH_MIP_NONE, 0) && jpt_mesh_mip_ask(l, 1, 0xFFFFFFFCu) && !jpt_mesh_mip_ask(l, 1, 3) &&
                  jpt_mesh_mip_ask(l, 1, 4));
            CHECK(!jpt_mesh_mip_ask(l, JPT_MESH_MIP_NONE, 5));
        }
        {
            /* The host binds the finest level it holds (want 0); a wanted level falls back smaller first. */
            const uint8_t held_levels[4] = { 0, 1, 0, 1 }, none[4] = { 0 };
            static jpt_mesh_pictures_t pictures;
            int held = -1;
            jpt_mesh_pictures_note(&pictures, 0x1000, 0x5000, 2);
            jpt_mesh_pictures_note(&pictures, 0, 0x5000, 1);
            CHECK(jpt_mesh_pictures_find(&pictures, 0x1000) && jpt_mesh_pictures_find(&pictures, 0x1000)->texture == 0x5000 &&
                  jpt_mesh_pictures_find(&pictures, 0x1000)->level == 2 && !jpt_mesh_pictures_find(&pictures, 0x2000) &&
                  !jpt_mesh_pictures_find(&pictures, 0));
            jpt_mesh_pictures_note(&pictures, 0x1000, 0x6000, 3);
            CHECK(jpt_mesh_pictures_find(&pictures, 0x1000)->texture == 0x6000 && mesh_draw_finest_picture(0x7000) == 0x7000);
            jpt_mesh_pictures_forget(&pictures, 0x2000);
            CHECK(jpt_mesh_pictures_find(&pictures, 0x1000) != NULL);
            jpt_mesh_pictures_forget(&pictures, 0x1000);
            CHECK(!jpt_mesh_pictures_find(&pictures, 0x1000));
            jpt_mesh_pictures_note(&pictures, 0x1000, 0x5000, 2);
            jpt_mesh_pictures_clear(&pictures);
            CHECK(!jpt_mesh_pictures_find(&pictures, 0x1000));
            CHECK(jpt_mesh_mip_capped(0, 4, 0, 512, 256) == 1 && jpt_mesh_mip_capped(0, 4, 1, 512, 256) == 0 &&
                  jpt_mesh_mip_capped(0, 4, 0, 256, 256) == 0 && jpt_mesh_mip_capped(3, 4, 0, 512, 256) == 3);
            CHECK(jpt_mesh_mip_bound(held_levels, 4, 1, &held) == 1 && held == 1);
            CHECK(jpt_mesh_mip_bound(held_levels, 4, 0, &held) == 1 && held == 0);
            CHECK(jpt_mesh_mip_bound(held_levels, 4, 2, &held) == 3 && held == 0);
            CHECK(jpt_mesh_mip_bound(held_levels, 3, 2, &held) == 1 && held == 0);
            CHECK(jpt_mesh_mip_bound(held_levels, 4, JPT_MESH_MIP_NONE, &held) == 3 && held == 1);
            CHECK(jpt_mesh_mip_bound(none, 4, 1, &held) == JPT_MESH_MIP_NONE && !held);
        }
    }
    mesh_draw_reset_stats();
    CHECK(!mesh_draw_enabled() && mesh_draw_offer(&mesh, l, 0, 0, ahead, NULL, 1, 7) == MESH_DRAW_OFF);
    mesh_draw_stats(&stats);
    CHECK(stats.offers == 1 && stats.outcomes[MESH_DRAW_OFF] == 1 && !strcmp(mesh_draw_outcome_name(MESH_DRAW_UNLIT), "not lit yet"));
    CHECK(!strcmp(mesh_draw_outcome_name(MESH_DRAW_OVERLAP), "over a software polygon") && !l->game_until);
    {
        /* Before the depth sort a transparent texel draws from half alpha; a stricter test the device has stays. */
        uint32_t func, ref;
        mesh_draw_cutout_state(8, 0, &func, &ref);
        CHECK(func == 7 && ref == 0x80);
        mesh_draw_cutout_state(5, 0x10, &func, &ref);
        CHECK(func == 7 && ref == 0x80);
        mesh_draw_cutout_state(7, 0xC0, &func, &ref);
        CHECK(func == 7 && ref == 0xC0);
        mesh_draw_cutout_state(2, 0x10, &func, &ref);
        CHECK(func == 2 && ref == 0x10);
    }
    /* After Direct3D is restored a mesh goes back to the game until the game has drawn it, in that frame or later. */
    CHECK(mesh_draw_before_restore(99, 100) && !mesh_draw_before_restore(100, 100) && !mesh_draw_before_restore(101, 100));
    CHECK(mesh_draw_before_restore(0xFFFFFFF0u, 5) && !mesh_draw_before_restore(5, 0xFFFFFFF0u));
    mesh_draw_device_restored();
    CHECK(mesh_draw_offer(&mesh, l, 0, 0, ahead, NULL, 1, 8) == MESH_DRAW_OFF);
    jpt_mesh_lightings_clear(&table);
    jpt_mesh_free(&mesh);
}

int main(void) {
    press(1, 1);
    CHECK(!jpt_geometry_allowed() && !jpt_geometry_enabled());
    for (unsigned i = 0; i < JPT_GAME_VERSION_COUNT; ++i) test_player_build_keeps_lifted_render(&jpt_game_versions[i]);
    jpt_geometry_allow(1);
    for (unsigned i = 0; i < JPT_GAME_VERSION_COUNT; ++i) {
        const char* lift = jpt_game_versions[i].lift;
        unsigned profile = !strcmp(lift, "lift116") ? 0u : !strcmp(lift, "lift_es117") ? 1u : 2u;
        const jpt_geometry_layout_t* layout = jpt_geometry_layout(profile);
        CHECK(layout && jpt_game_version_playable(&jpt_game_versions[i]));
        decode_layout(layout, 0x00400000u);
        decode_layout(layout, 0x72340000u);
        test_guest_hook(&jpt_game_versions[i], profile);
        test_retail_picker(&jpt_game_versions[i], "be.GRF", "TRckPlainsA-01");
        test_retail_picker(&jpt_game_versions[i], "ij.GRF", "V_CubanPalmA-12");
        test_retail_picker(&jpt_game_versions[i], "ij.GRF", "Vcanopy03-72");
        test_retail_picker(&jpt_game_versions[i], "ij.GRF", "V_CubanPalmA-120");
        test_stable_terrain(&jpt_game_versions[i]);
        test_stable_terrain_hooks(&jpt_game_versions[i]);
    }
    CHECK(!jpt_geometry_layout(3));
    test_terrain_node_limit();
    test_projection(640);
    test_projection(854);
    test_lifetime();
    test_aim();
    test_early_transparent();
    test_mesh_decode();
    test_mesh_address();
    test_mesh_lighting();
    test_mesh_host_path();
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
