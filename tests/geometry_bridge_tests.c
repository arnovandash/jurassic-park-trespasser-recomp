#include "guest_abi.h"
#include "continuous_3d.h"
#include "guest_features.h"
#include "host_policy.h"
#include "jpt_game_version.h"
#include "jpt_geometry_bridge.h"
#include "jpt_groff.h"
#include "jpt_level_session.h"
#include "jpt_szdd.h"
#include "jpt_wtd.h"
#include "override_registry.h"
#include "perf_sections.h"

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
        *value = 9;
        return 1;
    }
    return read_memory(&s_guest, address, value, sizeof *value);
}

static void original_mesh_render(void) {
    ++s_calls;
    CHECK(g_esp == s_stack && g_ecx == s_mesh);
    CHECK(g_eax == 1 && g_ebx == 2 && g_edx == 3 && g_esi == 4 && g_edi == 5 && g_ebp == 6);
    CHECK(g_flag_k == 2 && g_flag_a == 13 && g_flag_b == 23 && g_flag_cf == 1);
    g_esp += 28;
    g_eax = 0xFACEu;
}

static recomp_func_t s_terrain_texture;
static void st_texture_lifted(void);
int guest_override_install(uint32_t address, recomp_func_t replacement, recomp_func_t* original) {
    if (jpt_active_profile() && address == GVA(0x0049FB30)) {
        s_terrain_texture = replacement;
        *original = st_texture_lifted;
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
    test_projection(640);
    test_projection(854);
    test_lifetime();
    test_aim();
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
