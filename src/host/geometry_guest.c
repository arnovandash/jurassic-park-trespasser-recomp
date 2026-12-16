#include "guest_abi.h"
#include "continuous_3d.h"
#include "guest_features.h"
#include "jpt_geometry_bridge.h"
#include "jpt_level_session.h"
#include "perf_sections.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const struct {
    uint32_t mesh, instance, partition, planted;
} k_profiles[JPT_LIFT_COUNT] = {
    { 0x0064C540u, 0x0064B22Cu, 0x00519B20u, 0x0064C818u },
    { 0x0064D7A8u, 0x0064C490u, 0x004FFAB0u, 0x0064DA84u },
    { 0x0064F7A8u, 0x0064E490u, 0x00500FA0u, 0x0064FA84u },
};

static recomp_func_t s_render_lifted;
static unsigned s_keys, s_rejections, s_hits, s_progress, s_pass_seen;
static int s_invoked, s_measure;

enum { MESH_STATIC, MESH_MOVABLE, MESH_OTHER_SHAPE, MESH_OTHER_PASS, MESH_CLASSES };
static const char* const k_mesh_class[MESH_CLASSES] = {
    "static meshes", "movable meshes", "other shapes", "other passes (image cache, shadows, menus)",
};
static struct {
    unsigned world;
    uint32_t first_frame, last_frame;
    unsigned long long calls[MESH_CLASSES], polygons[MESH_CLASSES];
    double ms[MESH_CLASSES];
    char scene[64];
} s_cost;
static jpt_geometry_packet_t s_candidate;

static int read_guest(void* ctx, uint32_t address, void* dst, uint32_t size) {
    (void)ctx;
    if (!guest_readable(address, size)) return 0;
    memcpy(dst, (const void*)ADDR(address), size);
    return 1;
}

static int read_field(uint32_t base, uint32_t offset, void* out, uint32_t size) {
    return jpt_geometry_read(read_guest, NULL, base, offset, out, size);
}

static geometry_class_t instance_physics(uint32_t instance) {
    uint32_t info, physics;
    uint8_t flags = 0;
    if (!read_field(instance, 0x28, &info, 4) || !read_field(info, 0x0C, &physics, 4) ||
        (physics && !read_field(physics, 8, &flags, 1))) return GEOMETRY_UNKNOWN_PHYSICS;
    return physics && (flags & 2u) ? GEOMETRY_MOVABLE : GEOMETRY_STATIC;
}

geometry_class_t geometry_guest_class(uint32_t partition, uint32_t shape) {
    const jpt_lift_t lift = jpt_active_lift();
    uint32_t type;
    if (lift == JPT_LIFT_NONE || engine_partition_kind(MEM32(partition)) != ENGINE_PART_STATIC)
        return GEOMETRY_OTHER_PARTITION;
    if (MEM32(partition + 0x10) & PARTITION_ALWAYS_FACE) return GEOMETRY_FACING;
    if (!guest_read32(shape, &type) || (type != k_profiles[lift].mesh && type != k_profiles[lift].planted))
        return GEOMETRY_OTHER_MESH;
    return instance_physics(partition);
}

static unsigned main_scene(uint32_t context, unsigned lift, char* why, size_t size) {
    uint32_t main_renderer = 0, renderer = 0, settings = 0;
    uint8_t pass[3] = { 0 }, hardware = 0;
    unsigned failed = 0;
    if (g_cur_func != k_profiles[lift].partition) failed = 1u;
    else if (!guest_read32(GVA(0x006D2224), &main_renderer) || !main_renderer || !read_field(context, 0, &renderer, sizeof renderer) ||
             renderer != main_renderer) failed = 2u;
    else if (!guest_read32(renderer, &settings) || !read_field(settings, 0x39, pass, sizeof pass) || pass[0] || pass[2]) failed = 4u;
    else if (!read_field(context, 0x40, &hardware, 1) || hardware != 1) failed = 8u;
    if (failed && why)
        snprintf(why, size, "caller %08X, renderer %08X of %08X, flags %u/%u/%u, hardware %u", g_cur_func, renderer,
                 main_renderer, pass[0], pass[1], pass[2], hardware);
    return failed;
}

static int read_camera(jpt_geometry_packet_t* packet, uint32_t context, uint32_t shape_presence, uint32_t transform) {
    uint32_t camera, shape_world;
    uint8_t perspective;
    float p[8], projection[8];
    if (!read_field(shape_presence, 0x44, &shape_world, 4) || !read_field(shape_world, 0, p, sizeof p) ||
        !jpt_geometry_presence(p, packet->object_to_world) ||
        !read_field(transform, 0, packet->object_to_camera, sizeof packet->object_to_camera) ||
        !read_field(context, 0x0C, packet->world_to_camera, sizeof packet->world_to_camera) ||
        !read_field(context, 8, &camera, 4) || !read_field(camera, 0xA8, &perspective, 1) || perspective != 1 ||
        !read_field(camera, 0x74, packet->viewport + 2, 8) || !read_field(camera, 0x104, projection, sizeof projection))
        return 0;
    packet->viewport[0] = packet->viewport[1] = 0;
    packet->scale[0] = projection[0];
    packet->origin[0] = projection[1];
    packet->scale[1] = projection[2];
    packet->origin[1] = projection[3];
    packet->near_clip = projection[4];
    packet->far_clip = projection[5];
    packet->inv_z = projection[7];
    for (unsigned i = 0; i < 12; ++i) if (!isfinite(packet->world_to_camera[i])) return 0;
    float clip[4][4];
    return packet->inv_z > 0.0f && isfinite(packet->inv_z) &&
           jpt_geometry_clip_matrix(packet, packet->viewport[2], packet->viewport[3], clip);
}

static void reject_capture(jpt_geometry_reject_t reason, uint32_t mesh, const char* text) {
    if (!(s_rejections & (1u << reason))) {
        s_rejections |= 1u << reason;
        host_log("geometry", "geometry rejected mesh %08X: %s", mesh, text);
    }
    jpt_geometry_count_reject(reason);
    jpt_geometry_publish(-1);
}

static void capture_static_mesh(void) {
    uint32_t args[4], instance_type = 0, mesh_type = 0;
    char why[120];
    const jpt_lift_t lift = jpt_active_lift();
    const uint32_t mesh = g_ecx, world = jpt_session_world_generation();
    if (lift == JPT_LIFT_NONE || g_alias_entry) return;
    if (!world || jpt_session_level_loading()) {
        reject_capture(JPT_GEOMETRY_REJECT_PASS, mesh, "no level is running");
        return;
    }
    if (!read_field(g_esp, 4, args, sizeof args)) {
        reject_capture(JPT_GEOMETRY_REJECT_PASS, mesh, "unreadable render arguments");
        return;
    }
    const unsigned failed = main_scene(args[1], lift, why, sizeof why);
    if (failed) {
        if (!(s_pass_seen & failed)) {
            s_pass_seen |= failed;
            host_log("geometry", "geometry skipped mesh %08X (render pass check %u): %s", mesh, failed, why);
        }
        jpt_geometry_count_reject(JPT_GEOMETRY_REJECT_PASS);
        jpt_geometry_publish(-1);
        return;
    }
    jpt_geometry_count_candidate();
    const uint32_t target = jpt_geometry_target(world);
    if (target && target != args[0]) return;
    if (!guest_read32(mesh, &mesh_type) || mesh_type != k_profiles[lift].mesh ||
        !guest_read32(args[0], &instance_type) || instance_type != k_profiles[lift].instance) {
        snprintf(why, sizeof why, "mesh type %08X (wanted %08X), instance type %08X (wanted %08X)", mesh_type,
                 k_profiles[lift].mesh, instance_type, k_profiles[lift].instance);
        reject_capture(JPT_GEOMETRY_REJECT_TYPE, mesh, why);
        return;
    }
    if (instance_physics(args[0]) != GEOMETRY_STATIC) {
        reject_capture(JPT_GEOMETRY_REJECT_MOVABLE, mesh, "movable or invalid physics instance");
        return;
    }

    const jpt_geometry_packet_t* last = jpt_geometry_capture();
    jpt_geometry_packet_t* packet = &s_candidate;
    const int same = last->mesh == mesh && last->instance == args[0] && last->world == world && last->point_count;
    if (same) *packet = *last;
    packet->mesh = packet->lod = mesh;
    packet->instance = args[0];
    packet->world = world;
    if (!read_field(args[0], 0x2C, &packet->name, 4) || !guest_read32(GVA(0x006648F4), &packet->frame) ||
        !read_camera(packet, args[1], args[2], args[3])) {
        reject_capture(JPT_GEOMETRY_REJECT_CAMERA, mesh, "invalid scene camera or object transform");
        return;
    }
    if (!same && !jpt_geometry_decode(packet, jpt_geometry_layout(lift), read_guest, NULL)) {
        reject_capture(JPT_GEOMETRY_REJECT_DECODE, mesh, "unsupported material, topology or geometry range");
        return;
    }
    if (jpt_geometry_offer(packet) && !target && s_hits < 8u) {
        ++s_hits;
        host_log("geometry", "geometry aimed object %08X, instance %08X, mesh %08X, world %u, %u vertices, %u triangles",
                 packet->name, packet->instance, packet->mesh, world, packet->point_count, packet->triangle_count);
    }
}

static int scene_caller(void) {
    const jpt_lift_t lift = jpt_active_lift();
    return lift != JPT_LIFT_NONE && !g_alias_entry && g_cur_func == k_profiles[lift].partition;
}

static void log_hook_progress(void) {
    const jpt_geometry_stats_t* t = jpt_geometry_stats();
    if ((t->hooks == 1u || t->hooks == 1000u || t->hooks == 4000u) && s_progress < 3u) {
        ++s_progress;
        host_log("geometry", "geometry hook calls %u (scene %u), candidates %u, aimed %u, skipped %u/%u/%u/%u/%u", t->hooks,
                 t->scene_hooks, t->candidates, t->offered, t->rejected[0], t->rejected[1], t->rejected[2], t->rejected[3],
                 t->rejected[4]);
    }
}

static unsigned mesh_class(uint32_t* polygons) {
    const jpt_lift_t lift = jpt_active_lift();
    uint32_t args[2], type = 0, count = 0;
    *polygons = 0;
    if (lift == JPT_LIFT_NONE || !read_field(g_esp, 4, args, sizeof args) || main_scene(args[1], lift, NULL, 0))
        return MESH_OTHER_PASS;
    if (!guest_read32(g_ecx, &type) || (type != k_profiles[lift].mesh && type != k_profiles[lift].planted))
        return MESH_OTHER_SHAPE;
    if (read_field(g_ecx, jpt_geometry_layout(lift)->mesh_polygons, &count, 4)) *polygons = count;
    return instance_physics(args[0]) == GEOMETRY_STATIC ? MESH_STATIC : MESH_MOVABLE;
}

void geometry_guest_summary(void) {
    unsigned long long calls = 0;
    for (unsigned i = 0; i < MESH_CLASSES; ++i) calls += s_cost.calls[i];
    if (calls) {
        const double frames = (double)(s_cost.last_frame - s_cost.first_frame) + 1.0;
        host_log("geometry", "mesh renders in %s (world %u, %.0f frames), time inside CMesh::Render only (the game's polygon "
                 "flush after it is not included):", s_cost.scene[0] ? s_cost.scene : "no level", s_cost.world, frames);
        for (unsigned i = 0; i < MESH_CLASSES; ++i)
            if (s_cost.calls[i])
                host_log("geometry", "  %s: %llu calls (%.1f per frame), %llu polygons (%.0f per frame), %.1f ms (%.3f ms per frame)",
                         k_mesh_class[i], s_cost.calls[i], (double)s_cost.calls[i] / frames, s_cost.polygons[i],
                         (double)s_cost.polygons[i] / frames, s_cost.ms[i], s_cost.ms[i] / frames);
    }
    memset(&s_cost, 0, sizeof s_cost);
}

static void measured_render(void) {
    const unsigned world = jpt_session_world_generation();
    uint32_t polygons, frame = 0;
    const unsigned kind = mesh_class(&polygons);
    int64_t begin;
    if (world != s_cost.world) {
        const char* scene = jpt_session_current_scene();
        geometry_guest_summary();
        s_cost.world = world;
        snprintf(s_cost.scene, sizeof s_cost.scene, "%s", scene ? scene : "");
    }
    guest_read32(GVA(0x006648F4), &frame);
    if (!s_cost.first_frame) s_cost.first_frame = frame;
    s_cost.last_frame = frame;
    begin = perf_section_begin();
    s_render_lifted();
    s_cost.ms[kind] += perf_section_ms(begin, perf_section_begin());
    s_cost.calls[kind]++;
    s_cost.polygons[kind] += polygons;
}

static void mesh_render(void) {
    if (!s_invoked) {
        s_invoked = 1;
        host_log("geometry", "geometry CMesh::Render invoked from %08X, mesh %08X", g_cur_func, g_ecx);
    }
    if (jpt_geometry_enabled()) {
        jpt_geometry_count_hook(scene_caller());
        capture_static_mesh();
        log_hook_progress();
    }
    if (s_measure && !g_alias_entry) measured_render();
    else s_render_lifted();
}

void geometry_guest_hotkey(const char* source, int gameplay, int hardware, uint32_t now_ms) {
    if (!jpt_geometry_allowed()) return;
    const int allowed = gameplay && hardware;
    if (allowed && jpt_geometry_debounce(now_ms)) return;
    if (allowed) {
        jpt_geometry_toggle();
        s_rejections = s_hits = s_progress = s_pass_seen = 0;
    }
    if (s_keys < 24u) {
        ++s_keys;
        host_log("geometry", "geometry %s %s", source, !gameplay ? "ignored outside gameplay" :
                 !hardware ? "requires a hardware renderer" : jpt_geometry_enabled() ? "enabled" : "disabled");
    }
}

void geometry_guest_install(void) {
    const uint32_t entry = GVA(0x005194F0);
    s_invoked = 0;
    s_keys = s_rejections = s_hits = s_progress = s_pass_seen = 0;
    memset(&s_cost, 0, sizeof s_cost);
    s_measure = host_perf_logging();
    if (!jpt_geometry_allowed() && !s_measure) return;
    if (guest_override_install(entry, mesh_render, &s_render_lifted))
        host_log("geometry", "geometry profile %s, CMesh::Render %08X", jpt_active_profile()->id, entry);
}
