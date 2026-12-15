#include "continuous_3d.h"
#include "guest_abi.h"
#include "guest_features.h"
#include "jpt_geometry_bridge.h"
#include "jpt_level_session.h"

#include <float.h>
#include <math.h>
#include <string.h>

#define OBJECTS 32768u
#define CULL_FACTOR GVA(0x006634EC)
#define CAMERA_XY GVA(0x0066FBB8)
#define GROUP_SLOTS 8192u

typedef struct {
    uint32_t partition, first, world;
    float scale, band;
    double reach;
} group_range_t;

static group_range_t groups[2][GROUP_SLOTS];
static struct {
    int active, generated_mips, eligible, bypass;
    uint32_t children_only, partition, shape;
    unsigned world, level;
} s;

void continuous_level(void) {
    if (!s.active) return;
    memset(groups, 0, sizeof groups);
    s.world = jpt_session_world_generation();
    s.level = jpt_session_levels();
    s.children_only = s.partition = 0;
    s.eligible = s.bypass = 0;
}

void continuous_configure(int modern, const char* option, int generated_mips) {
    memset(&s, 0, sizeof s);
    s.active = modern && option && !strcmp(option, "1");
    s.generated_mips = generated_mips;
    continuous_level();
}

int continuous_active(void) { return s.active; }

int continuous_refuse(uint32_t partition, uint32_t release) {
    if (!s.active || !s.bypass || partition != s.partition) return 0;
    s.bypass = 0;
    if (MEM32(partition + 24u)) {
        uint32_t caller = g_cur_func;
        int released = guest_call_keep(release, partition, NULL, 0, NULL);
        g_cur_func = caller;
        if (!released || MEM32(partition + 24u))
            host_stop_level("Continuous 3D could not release an object image cache");
    }
    g_eax = 0;
    GUEST_RETURN_STDCALL(0);
    return 1;
}

static int read_pose(uint32_t base, uint32_t offset, float* dst, uint32_t bytes) {
    if (!base || base > UINT32_MAX - offset || !guest_readable(base + offset, bytes)) return 0;
    memcpy(dst, (const void*)ADDR(base + offset), bytes);
    return 1;
}

static float real32(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static float compact_square(uint32_t address) {
    return real32((uint32_t)MEM16(address) << 16);
}

void GHOOK(0x00478D10)(void) { if (s.active) g_ecx = g_eax; }
void GHOOK(0x00478DC0)(void) { if (s.active) g_ecx = g_eax; }

static unsigned group_slot(uint32_t p) { return (p * 2654435761u) >> 19; }

void continuous_bounds_changed(uint32_t p) {
    if (!s.active) return;
    for (unsigned depth = 0; p && depth < 64u && guest_readable(p, 40); ++depth) {
        unsigned i = group_slot(p);
        for (unsigned pass = 0; pass < 2; ++pass)
            if (groups[pass][i].partition == p) groups[pass][i].partition = 0;
        p = MEM32(p + 36u);
    }
}

static int center_xy(uint32_t p, float xy[2]) {
    uint32_t type = MEM32(p);
    if (type == VTABLE_PARTITION_SPACE || type == VTABLE_PARTITION_SPACE_QUERY)
        return read_pose(p, 40, xy, 8);
    return type != VTABLE_PARTITION && read_pose(p, 48, xy, 8);
}

/* Keep the envelope in metres. Scale the child's square once, never the displacement. */
static double child_reach(uint32_t p, unsigned shadow, float scale, float band, unsigned world,
                          unsigned depth, unsigned* budget) {
    uint32_t first = MEM32(p + 32u);
    group_range_t* cached = &groups[shadow][group_slot(p)];
    if (cached->partition == p && cached->first == first && cached->world == world &&
        cached->scale == scale && cached->band == band) return cached->reach;
    float origin[2], xy[2];
    if (depth >= 64u || !center_xy(p, origin)) return INFINITY;
    double reach = 0;
    for (uint32_t c = first; c; c = MEM32(c + 28u)) {
        if (!*budget || !guest_readable(c, 40) || !center_xy(c, xy)) return INFINITY;
        --*budget;
        float square = engine_partition_kind(MEM32(c)) == ENGINE_PART_SPATIAL ? 0.0f :
                       compact_square(c + 6u + 2u * shadow);
        double r = sqrt((double)square * scale) * band;
        double dx = (double)xy[0] - origin[0], dy = (double)xy[1] - origin[1];
        if (!isfinite(r) || !isfinite(dx) || !isfinite(dy)) return INFINITY;
        if (MEM32(c + 32u))
            r = fmax(r, child_reach(c, shadow, scale, band, world, depth + 1u, budget));
        reach = fmax(reach, sqrt(dx * dx + dy * dy) + r);
    }
    *cached = (group_range_t){ p, first, world, scale, band, reach };
    return reach;
}

static int main_view(void) {
    uint32_t renderer = MEM32(g_ebp - 40u);
    if (!renderer || renderer != MEM32(GVA(0x006D2224))) return 0;
    uint32_t settings = MEM32(renderer);
    return settings && !MEM8(settings + 57u) && !MEM8(settings + 59u);
}

void GHOOK(0x00475AC0)(void) { continuous_bounds_changed(g_ecx); }

static void visit_children(unsigned shadow) {
    s.children_only = 0;
    if (!s.active || (g_eax & 255u) || !MEM32(g_ebx + 32u) || (!shadow && !main_view())) return;
    if (s.world != jpt_session_world_generation() || s.level != jpt_session_levels()) continuous_level();
    float scale = real32(MEM32(CULL_FACTOR + shadow * 4u));
    float band = shadow ? 1.0f : fmaxf(1.0f, engine_world_detail()->cull_hysteresis);
    unsigned budget = OBJECTS;
    double r = child_reach(g_ebx, shadow, scale, band, s.world, 0, &budget);
    /* Allow for rounding of both the camera distance and the guest's product. */
    if (real32(MEM32(g_ebp - 36u)) > r * r * (1.0 + 8.0 * FLT_EPSILON)) return;
    s.children_only = g_ebx;
    g_eax |= 1u;
}

void GHOOK(0x00519B8C)(void) { visit_children(1); }

void GHOOK(0x00519B77)(void) { visit_children(0); }

void GHOOK(0x0051A343)(void) {
    if (!s.active) return;
    if (s.world != jpt_session_world_generation() || s.level != jpt_session_levels()) continuous_level();
    s.eligible = s.bypass = 0;
    s.partition = g_ebx;
    if (s.children_only == g_ebx) {
        s.bypass = 1;
        return;
    }
    if (!main_view()) return;
    s.shape = MEM32(g_ebp + 16u);
    geometry_class_t kind = geometry_guest_class(g_ebx, s.shape);
    uint32_t flags = MEM32(g_ebx + 16u);
    const uint32_t rigid = PARTITION_USES_MESH | PARTITION_HARDWARE_ABLE;
    s.eligible = kind == GEOMETRY_STATIC ||
                 (kind == GEOMETRY_MOVABLE &&
                  MEM32(g_ebx) == VTABLE_INSTANCE && (flags & rigid) == rigid);
    s.bypass = s.eligible || MEM32(g_ebx + 32u) || engine_partition_kind(MEM32(g_ebx)) == ENGINE_PART_SPATIAL;
}

void GHOOK(0x0051A4B9)(void) {
    if (s.children_only && s.children_only == g_ebx) g_edi = GVA(0x00669B90);
}

void GHOOK(0x0051A516)(void) {
    if (s.active && s.eligible && s.partition == g_ebx && s.shape == g_edi)
        g_ecx &= ~255u;
}

void GHOOK(0x0051A5E3)(void) {
    if (s.children_only && s.children_only == g_ebx) {
        /* The epilogue releases EDI after visiting the children. */
        g_edi = MEM32(g_ebp + 16u);
        s.children_only = 0;
    }
    s.eligible = s.bypass = 0;
}

static int opaque_mesh(uint32_t mesh) {
    const jpt_geometry_layout_t* layout = jpt_geometry_layout(jpt_active_lift());
    if (!layout || !guest_readable(mesh, layout->mesh_polygons + 8u)) return 0;
    uint32_t array = mesh + layout->mesh_polygons;
    uint32_t n = MEM32(array), polygon = MEM32(array + 4u);
    if (!polygon || !n || n > UINT16_MAX || !guest_readable(polygon, n * layout->polygon_stride)) return 0;
    uint32_t last_surface = 0;
    for (uint32_t i = 0; i < n; ++i, polygon += layout->polygon_stride) {
        if (MEM32(polygon + layout->polygon_flags) & layout->occluder_mask) continue;
        uint32_t surface = MEM32(polygon + layout->polygon_surface), texture, flags;
        if (surface && surface == last_surface) continue;
        if (!surface || surface > UINT32_MAX - layout->surface_texture ||
            !guest_read32(surface + layout->surface_texture, &texture) || !texture ||
            texture > UINT32_MAX - layout->texture_flags || !guest_read32(texture + layout->texture_flags, &flags) ||
            (flags & layout->transparency_mask)) return 0;
        last_surface = surface;
    }
    return last_surface != 0;
}

static int proxy_covered(uint32_t p, uint32_t mesh) {
    if (geometry_guest_class(p, mesh) != GEOMETRY_STATIC ||
        !(MEM32(p + 16u) & PARTITION_USES_MESH)) return 0;
    uint32_t info = MEM32(p + 40u), render_type;
    if (!guest_read32(info + 8u, &render_type) || render_type != mesh) return 0;
    int32_t priority = (int32_t)MEM32(CULL_FACTOR - 4u);
    uint32_t parent = p;
    for (unsigned i = 0; parent && i < 64; ++i) {
        if (!guest_readable(parent, 40)) return 0;
        uint32_t flags = MEM32(parent + 16u);
        if (!(flags & 16u) || (int)((flags & 15u) ^ 8u) - 8 > priority) return 0;
        parent = MEM32(parent + 36u);
    }
    float pose[8], matrix[12];
    if (parent || !read_pose(p, 48, pose, sizeof pose) || !jpt_geometry_presence(pose, matrix)) return 0;
    float dx = real32(MEM32(CAMERA_XY)) - pose[0], dy = real32(MEM32(CAMERA_XY + 4u)) - pose[1];
    float square = dx * dx + dy * dy;
    if (!(square < compact_square(p + 6u) * real32(MEM32(CULL_FACTOR))) ||
        engine_projected_cull(ENGINE_PART_STATIC, 1, sqrtf(compact_square(p + 12u)), square,
                              widescreen_pixels_per_metre())) return 0;
    return opaque_mesh(mesh);
}

void GHOOK(0x006309D7)(void) {
    /* Only change the local count. The mesh reference and child walk belong to GetOccludePolygons. */
    if (s.active && g_ecx && !proxy_covered(g_esi, g_eax)) g_ecx = 0;
}

void GHOOK(0x0053A76D)(void) {
    if (s.active) g_ecx = continuous_texture_area(g_eax, g_ecx);
}

static int use_root_mip(uint32_t poly) {
    if (!s.active || !s.generated_mips || !continuous_cutout(MEM32(poly + 8u))) return 0;
    uint32_t texture = MEM32(poly + 12u);
    if (!texture || MEM32(texture + 32u) > 6u) return 0;
    uint32_t raster = MEM32(texture + 8u);
    if (!raster || raster == GVA(0x00669B90) || !guest_readable(raster, 16)) return 0;
    uint32_t w = MEM32(raster + 8u), h = MEM32(raster + 12u);
    return w && h && !(w & (w - 1u)) && !(h & (h - 1u));
}

void GHOOK(0x0053A8E6)(void) {
    if (s.active && s.generated_mips && MEM8(g_esp + 40u) && (MEM8(g_edi + 114u) || MEM32(g_edi + 116u)) &&
        use_root_mip(g_edi)) g_ecx = 0x7F7FFFFFu;
}

void GHOOK(0x0053A985)(void) {
    if (g_eax && (g_ebx & 255u) && use_root_mip(g_ebp)) g_eax = 0;
}
