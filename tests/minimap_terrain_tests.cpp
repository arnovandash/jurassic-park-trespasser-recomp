/* The minimap's terrain appearance: the textures of a level's world sampled into its map grid, layered as the engine
 * layers them, without a window. Synthetic worlds, sets and swap files; the retail levels when they are installed. */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "jpt_compat.h"
#include "jpt_custom_level.h"
#include "jpt_fs.h"
#include "jpt_groff.h"
#include "jpt_level_world.h"
#include "jpt_level_session.h"
#include "level_fixtures.h"
#include "level_guide.h"
#include "minimap.h"
#include "minimap_terrain.h"
#include "texhw_fixture.h"

static unsigned g_checks, g_failures;
#define CHECK(c)                                          \
    do {                                                  \
        g_checks++;                                       \
        if (!(c)) {                                       \
            g_failures++;                                 \
            std::printf("FAILED line %d: %s\n", __LINE__, #c); \
        }                                                 \
    } while (0)

extern "C" void host_log(const char* tag, const char* fmt, ...) { (void)tag, (void)fmt; }

namespace {

using fixtures::MeshShape;
using fixtures::TerrainTexture;
using fixtures::WorldShape;

class TestDirectory {
public:
    explicit TestDirectory(const char* purpose) {
        const auto parent = std::filesystem::canonical(std::filesystem::temp_directory_path());
        const auto serial = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < 100; ++i) {
            auto candidate = parent / (std::string("jpt-minimap-") + purpose + "-" + std::to_string(serial) + "-" + std::to_string(i));
            if (!std::filesystem::create_directory(candidate)) continue;
            path = std::move(candidate);
            return;
        }
        std::abort();
    }

    ~TestDirectory() {
        std::error_code ec;
        if (!path.empty() && path.is_absolute() && std::filesystem::canonical(path, ec) == path)
            std::filesystem::remove_all(path, ec);
    }

    std::filesystem::path path;
};

struct Fixture {
    std::string world, pid, swp;
    std::vector<minimap_run_t> runs;
    minimap_bounds_t bounds{};
    minimap_level_map_t map{};
    minimap_terrain_source_t source{};
};

Fixture MakeFixture(bool hole, bool missing_snow) {
    Fixture f;
    WorldShape shape;
    MeshShape base;
    base.name = "TrnPlacement-00";
    base.type = "TerrainPlacement";
    base.texture = "Map\\test\\base.bmp";
    base.quad = true;
    base.size = 20.0f;
    shape.meshes.push_back(base);
    const char* names[] = {"snow", "sand", "grass", "rock", "overlay"};
    const float xs[] = {0, 10, 0, 10, 0};
    const float ys[] = {0, 0, 10, 10, 0};
    const float sizes[] = {10, 10, 10, 10, 4};
    for (int i = 0; i < 5; i++) {
        MeshShape m;
        m.name = std::string("TrnObj_") + char('A' + i) + "-00";
        m.type = "CTerrainObj";
        m.texture = std::string("Map\\test\\") + names[i] + ".bmp";
        m.quad = true;
        m.size = sizes[i];
        m.x = xs[i];
        m.y = ys[i];
        m.height = i + 1;
        if (i == 4) m.height = 10;
        shape.meshes.push_back(m);
    }
    f.world = fixtures::MakeWorld(shape);

    std::vector<TerrainTexture> textures = {
        {"Map\\test\\base.bmp", {0x404040}, 17, 64, 64, false, 0},
        {"Map\\test\\snow.bmp", {0xF8F8F8, 0xE8E8E8, 0xD8D8D8, 0xC8C8C8}, 1, 64, 64, false, 2},
        {"Map\\test\\sand.bmp", {0xE0C080, 0xD0B070, 0xC0A060, 0xB09050}, 5, 64, 64, false, 2},
        {"Map\\test\\grass.bmp", {0x408040, 0x307030, 0x206020, 0x105010}, 9, 64, 64, false, 2},
        {"Map\\test\\rock.bmp", {0x908080, 0x807070, 0x706060, 0x605050}, 13, 64, 64, false, 2},
        {"Map\\test\\overlay.bmp", {0xFF0000, 0xFF0000, 0xFF0000, 0xFF0000}, 20, 64, 64, true, hole ? 3 : 0},
    };
    if (missing_snow) textures.erase(textures.begin() + 1);
    std::vector<uint32_t> palette(20, 0x101010);
    palette[0] = 0xF8F8F8, palette[1] = 0xE8E8E8, palette[2] = 0xD8D8D8, palette[3] = 0xC8C8C8;
    palette[4] = 0xE0C080, palette[5] = 0xD0B070, palette[6] = 0xC0A060, palette[7] = 0xB09050;
    palette[8] = 0x408040, palette[9] = 0x307030, palette[10] = 0x206020, palette[11] = 0x105010;
    palette[12] = 0x908080, palette[13] = 0x807070, palette[14] = 0x706060, palette[15] = 0x605050;
    palette[16] = 0x404040;
    palette[19] = 0xFF0000;
    f.pid = fixtures::TerrainSet(textures, palette, &f.swp);
    f.bounds.id = "TEST";
    f.bounds.min_x = 0;
    f.bounds.min_y = 0;
    f.bounds.max_x = 20;
    f.bounds.max_y = 20;
    f.map.id = "TEST";
    f.map.cols = 20;
    f.map.rows = 20;
    for (int r = 0; r < 20; r++) f.runs.push_back({0, 20, (uint8_t)r, MM_KIND_LAND});
    f.map.runs = f.runs.data();
    f.map.count = (uint16_t)f.runs.size();
    f.source.has_root = 1;
    f.source.review = 1;
    f.source.root_min_x = 0;
    f.source.root_min_y = 0;
    f.source.root_max_x = 20;
    f.source.root_max_y = 20;
    return f;
}

jpt_groff_t* Open(const Fixture& f) {
    char problem[256];
    jpt_groff_t* g = jpt_groff_open("test.grf", (const uint8_t*)f.world.data(), f.world.size(), problem, sizeof problem);
    if (!g) std::printf("world: %s\n", problem);
    return g;
}

int Build(const Fixture& f, minimap_terrain_t* terrain) {
    jpt_groff_t* g = Open(f);
    if (!g) return 0;
    const int ok = minimap_terrain_build(g, (const uint8_t*)f.pid.data(), f.pid.size(), (const uint8_t*)f.swp.data(), f.swp.size(),
                                         &f.bounds, &f.map, &f.source, NULL, NULL, terrain);
    jpt_groff_close(g);
    if (!ok) std::printf("expected fallback: %s\n", terrain->note);
    return ok;
}

uint32_t At(const minimap_terrain_t& t, float x, float y) {
    uint32_t c = 0;
    minimap_terrain_cell(&t, x, y, &c);
    return c;
}

struct ReviewImage {
    int cols = 0, rows = 0;
    std::vector<uint8_t> rgb;
    ReviewImage(int c, int r) : cols(c), rows(r), rgb((std::size_t)c * r * 3) {}
    void Set(int c, int r, uint8_t red, uint8_t green, uint8_t blue) {
        if (c < 0 || r < 0 || c >= cols || r >= rows) return;
        const std::size_t at = ((std::size_t)r * cols + c) * 3;
        rgb[at] = red, rgb[at + 1] = green, rgb[at + 2] = blue;
    }
    void Blend(int c, int r, uint8_t red, uint8_t green, uint8_t blue, float alpha) {
        if (c < 0 || r < 0 || c >= cols || r >= rows) return;
        const std::size_t at = ((std::size_t)r * cols + c) * 3;
        rgb[at] = (uint8_t)(rgb[at] * (1.0f - alpha) + red * alpha);
        rgb[at + 1] = (uint8_t)(rgb[at + 1] * (1.0f - alpha) + green * alpha);
        rgb[at + 2] = (uint8_t)(rgb[at + 2] * (1.0f - alpha) + blue * alpha);
    }
};

static void WriteImage(const std::filesystem::path& path, const ReviewImage& image) {
    std::ofstream file(path, std::ios::binary);
    file << "P6\n" << image.cols << " " << image.rows << "\n255\n";
    file.write((const char*)image.rgb.data(), (std::streamsize)image.rgb.size());
}

static bool InsideQuad(float px, float py, const float x[4], const float y[4]) {
    float sign = 0.0f;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) & 3;
        const float cross = (x[j] - x[i]) * (py - y[i]) - (y[j] - y[i]) * (px - x[i]);
        if (std::fabs(cross) < 1e-5f) continue;
        if (sign == 0.0f) sign = cross;
        else if (sign * cross < 0.0f) return false;
    }
    return sign != 0.0f;
}

static void FillQuad(ReviewImage& image, const minimap_terrain_t& terrain, const float x[4], const float y[4], uint8_t red,
                     uint8_t green, uint8_t blue, float alpha) {
    const float span_x = terrain.max_x - terrain.min_x, span_y = terrain.max_y - terrain.min_y;
    int c0 = (int)((std::min(std::min(x[0], x[1]), std::min(x[2], x[3])) - terrain.min_x) / span_x * image.cols) - 1;
    int c1 = (int)((std::max(std::max(x[0], x[1]), std::max(x[2], x[3])) - terrain.min_x) / span_x * image.cols) + 1;
    int r0 = (int)((terrain.max_y - std::max(std::max(y[0], y[1]), std::max(y[2], y[3]))) / span_y * image.rows) - 1;
    int r1 = (int)((terrain.max_y - std::min(std::min(y[0], y[1]), std::min(y[2], y[3]))) / span_y * image.rows) + 1;
    if (c0 < 0) c0 = 0;
    if (r0 < 0) r0 = 0;
    if (c1 >= image.cols) c1 = image.cols - 1;
    if (r1 >= image.rows) r1 = image.rows - 1;
    for (int r = r0; r <= r1; r++)
        for (int c = c0; c <= c1; c++) {
            const float px = terrain.min_x + ((float)c + 0.5f) / image.cols * span_x;
            const float py = terrain.max_y - ((float)r + 0.5f) / image.rows * span_y;
            if (InsideQuad(px, py, x, y)) image.Blend(c, r, red, green, blue, alpha);
        }
}

static void DrawLandmarks(ReviewImage& image, const minimap_terrain_t& terrain, const minimap_level_map_t& map, bool textured) {
    for (int i = 0; i < map.landmark_count; i++) {
        const minimap_landmark_t& l = map.landmarks[i];
        if (textured && l.kind == MM_LM_ROAD) continue;
        uint8_t red = 0x99, green = 0x99, blue = 0x99;
        if (l.kind == MM_LM_WALL) red = 0x77, green = 0x77, blue = 0x70;
        else if (l.kind == MM_LM_ROAD) red = 0x86, green = 0x7B, blue = 0x5B;
        else if (l.kind == MM_LM_GATE) red = 0xC0, green = 0x82, blue = 0x38;
        FillQuad(image, terrain, l.x, l.y, red, green, blue, l.kind == MM_LM_WALL ? 0.55f : 0.72f);
    }
    for (int i = 0; i < map.vehicle_count; i++) {
        const minimap_vehicle_t& v = map.vehicles[i];
        const int scale = v.size >= 2 ? 4 : v.size == 1 ? 3 : 2;
        const float span_x = terrain.max_x - terrain.min_x, span_y = terrain.max_y - terrain.min_y;
        const int c = (int)((v.x - terrain.min_x) / span_x * image.cols);
        const int r = (int)((terrain.max_y - v.y) / span_y * image.rows);
        for (int dy = -scale; dy <= scale; dy++)
            for (int dx = -scale; dx <= scale; dx++)
                if (dx * dx + dy * dy <= scale * scale) image.Set(c + dx, r + dy, 0xE8, 0xD8, 0x48);
    }
}

static void GuideCells(const minimap_level_map_t& map, std::vector<uint8_t>& cells) {
    cells.assign((std::size_t)map.cols * map.rows, 0);
    for (int i = 0; i < map.count; i++) {
        const minimap_run_t& run = map.runs[i];
        if (run.row >= map.rows) continue;
        for (int c = run.start; c < run.start + run.len && c < map.cols; c++) cells[(std::size_t)run.row * map.cols + c] = run.kind;
    }
}

static uint8_t GuideAt(const std::vector<uint8_t>& cells, const minimap_terrain_t& terrain, const minimap_level_map_t& map, int c,
                       int r) {
    const float x = terrain.min_x + ((float)c + 0.5f) / terrain.cols * (terrain.max_x - terrain.min_x);
    const float y = terrain.max_y - ((float)r + 0.5f) / terrain.rows * (terrain.max_y - terrain.min_y);
    int gx = (int)((x - terrain.min_x) / (terrain.max_x - terrain.min_x) * map.cols);
    int gy = (int)((terrain.max_y - y) / (terrain.max_y - terrain.min_y) * map.rows);
    if (gx < 0) gx = 0;
    if (gy < 0) gy = 0;
    if (gx >= map.cols) gx = map.cols - 1;
    if (gy >= map.rows) gy = map.rows - 1;
    return cells[(std::size_t)gy * map.cols + gx];
}

static ReviewImage TerrainImage(const minimap_terrain_t& terrain, const minimap_level_map_t& map, bool landmarks) {
    ReviewImage image(terrain.cols, terrain.rows);
    std::vector<uint8_t> cells;
    GuideCells(map, cells);
    for (int r = 0; r < terrain.rows; r++)
        for (int c = 0; c < terrain.cols; c++) {
            uint32_t value = terrain.cells[(std::size_t)r * terrain.cols + c];
            if (value >> 24) {
                image.Set(c, r, (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value);
            } else {
                image.Set(c, r, 10, 15, 13);
            }
        }
    /* The panel draws the guide's water over the raster, so the picture does too. */
    for (int r = 0; r < terrain.rows; r++)
        for (int c = 0; c < terrain.cols; c++)
            if (GuideAt(cells, terrain, map, c, r) == MM_KIND_WATER) image.Set(c, r, 0x20, 0x60, 0xC0);
    if (landmarks) DrawLandmarks(image, terrain, map, true);
    return image;
}

static ReviewImage GuideImage(const minimap_terrain_t& terrain, const minimap_level_map_t& map, bool landmarks) {
    ReviewImage image(terrain.cols, terrain.rows);
    std::vector<uint8_t> cells;
    GuideCells(map, cells);
    for (int r = 0; r < terrain.rows; r++)
        for (int c = 0; c < terrain.cols; c++) {
            const uint8_t guide = GuideAt(cells, terrain, map, c, r);
            if (guide == MM_KIND_LAND) image.Set(c, r, 0x2B, 0x4C, 0x26);
            else if (guide == MM_KIND_WATER) image.Set(c, r, 0x20, 0x60, 0xC0);
            else image.Set(c, r, 10, 15, 13);
        }
    if (landmarks) DrawLandmarks(image, terrain, map, false);
    return image;
}

static void WritePpm(const std::filesystem::path& path, const minimap_terrain_t& terrain, const minimap_level_map_t& map, int old) {
    WriteImage(path, old ? GuideImage(terrain, map, true) : TerrainImage(terrain, map, true));
}

static void WriteCoverage(const std::filesystem::path& path, const minimap_terrain_t& terrain, const minimap_level_map_t& map,
                          uint64_t* guide_land, uint64_t* painted, uint64_t* both, uint64_t* outside) {
    ReviewImage image(terrain.cols, terrain.rows);
    std::vector<uint8_t> cells;
    GuideCells(map, cells);
    uint64_t land = 0, paint = 0, covered = 0, beyond = 0;
    for (int r = 0; r < terrain.rows; r++)
        for (int c = 0; c < terrain.cols; c++) {
            const bool has = (terrain.cells[(std::size_t)r * terrain.cols + c] >> 24) != 0;
            const uint8_t guide = GuideAt(cells, terrain, map, c, r);
            const bool is_land = guide == MM_KIND_LAND, is_water = guide == MM_KIND_WATER;
            if (is_land) land++;
            if (has) paint++;
            if (is_land && has) covered++;
            if (has && is_water) beyond++;
            if (is_land && has) image.Set(c, r, 0x78, 0x96, 0x6E);
            else if (is_land) image.Set(c, r, 0xB4, 0x28, 0x28);
            else if (is_water && has) image.Set(c, r, 0xC8, 0xB4, 0x28);
            else if (is_water) image.Set(c, r, 0x20, 0x60, 0xC0);
            else if (has) image.Set(c, r, 0xC0, 0x30, 0xC0);
            else image.Set(c, r, 10, 15, 13);
        }
    WriteImage(path, image);
    if (guide_land) *guide_land = land;
    if (painted) *painted = paint;
    if (both) *both = covered;
    if (outside) *outside = beyond;
}

static void WriteContributions(const std::filesystem::path& path, const minimap_terrain_t& terrain) {
    const double cell_area = (terrain.max_x - terrain.min_x) * (terrain.max_y - terrain.min_y) /
                             ((double)terrain.cols * terrain.rows);
    std::vector<const minimap_terrain_contribution_t*> entries;
    double total = 0;
    for (unsigned i = 0; i < terrain.contribution_count; i++) {
        const auto& entry = terrain.contributions[i];
        if (!entry.cells) continue;
        entries.push_back(&entry);
        total += entry.cells;
    }
    std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->cells > b->cells; });
    std::ofstream file(path);
    file << "Type\tID\tMaterial\tArea_m2\tShare_percent\n";
    for (const auto* entry : entries) {
        const auto index = entry - terrain.contributions;
        const char* type = entry->base ? "Base" : (unsigned)(index + 1) == terrain.contribution_count ? "Fallback" : "Layer";
        file << type << '\t' << index + 1 << '\t' << entry->name << '\t' << entry->cells * cell_area << '\t'
             << 100.0 * entry->cells / total << '\n';
    }
}

static void WriteMaterials(const std::filesystem::path& path, const minimap_terrain_t& terrain) {
    ReviewImage image(terrain.cols, terrain.rows);
    if (!terrain.contributors) return;
    for (int r = 0; r < terrain.rows; r++)
        for (int c = 0; c < terrain.cols; c++) {
            const unsigned id = terrain.contributors[(std::size_t)r * terrain.cols + c];
            if (!id) continue;
            const uint32_t colour = id * 2654435761u;
            image.Set(c, r, (uint8_t)(48 + ((colour >> 16) & 159)), (uint8_t)(48 + ((colour >> 8) & 159)),
                      (uint8_t)(48 + (colour & 159)));
        }
    WriteImage(path, image);
}

static void WriteReviews(const std::filesystem::path& dir, const char* level, const minimap_terrain_t& terrain,
                         const minimap_level_map_t& map) {
    const auto stem = (dir / level).string();
    WriteImage(stem + "_guide.ppm", GuideImage(terrain, map, true));
    WriteImage(stem + "_terrain.ppm", TerrainImage(terrain, map, false));
    WriteImage(stem + "_landmarks.ppm", TerrainImage(terrain, map, true));
    WriteCoverage(stem + "_coverage.ppm", terrain, map, nullptr, nullptr, nullptr, nullptr);
    WriteMaterials(stem + "_materials.ppm", terrain);
    WriteContributions(stem + "_materials.tsv", terrain);
    ReviewImage roads(terrain.cols, terrain.rows);
    for (int i = 0; i < map.landmark_count; i++) {
        const auto& landmark = map.landmarks[i];
        if (landmark.kind == MM_LM_ROAD) FillQuad(roads, terrain, landmark.x, landmark.y, 255, 255, 255, 1.0f);
    }
    WriteImage(stem + "_road_guide.ppm", roads);
    std::ofstream report(stem + "_bounds.tsv");
    report << terrain.min_x << '\t' << terrain.min_y << '\t' << terrain.max_x << '\t' << terrain.max_y << '\n';
}

int Near(uint32_t a, uint32_t b, int delta = 8) {
    for (int shift : {16, 8, 0}) {
        const int x = (a >> shift) & 0xFF, y = (b >> shift) & 0xFF;
        if (std::abs(x - y) > delta) return 0;
    }
    return 1;
}

void TestMaterials() {
    Fixture f = MakeFixture(false, false);
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    CHECK(t.cols == 27 && t.rows == 27 && t.cells);
    CHECK(t.materials >= 5 && t.missing == 0 && t.triangles >= 8);
    const uint32_t snow = At(t, 5, 5), sand = At(t, 15, 5), grass = At(t, 5, 15), rock = At(t, 15, 15);
    CHECK((snow >> 16 & 0xFF) > 200 && (snow >> 8 & 0xFF) > 200 && (snow & 0xFF) > 200);
    CHECK((sand >> 16 & 0xFF) > 180 && (sand >> 8 & 0xFF) > 140 && (sand & 0xFF) < 160);
    CHECK((grass >> 8 & 0xFF) > (grass >> 16 & 0xFF) && (grass >> 8 & 0xFF) > (grass & 0xFF));
    CHECK((rock >> 16 & 0xFF) < 180 && (rock >> 16 & 0xFF) > (rock & 0xFF));
    CHECK(!Near(snow, sand, 20) && !Near(sand, grass, 20) && !Near(grass, rock, 20));
    if (const char* preview = std::getenv("JPT_MINIMAP_PREVIEW")) {
        std::error_code ec;
        std::filesystem::create_directories(preview, ec);
        WritePpm(std::filesystem::path(preview) / "snow_old.ppm", t, f.map, 1);
        WritePpm(std::filesystem::path(preview) / "snow_new.ppm", t, f.map, 0);
    }
    minimap_terrain_free(&t);
}

void TestSpatialAndLayers() {
    Fixture f = MakeFixture(false, false);
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    const uint32_t a = At(t, 2, 8), b = At(t, 8, 2), c = At(t, 8, 8);
    CHECK(!Near(a, b, 12) && !Near(a, c, 12) && !Near(b, c, 12));
    minimap_terrain_free(&t);
}

double Coverage(const minimap_terrain_t& terrain, const char* name) {
    for (unsigned i = 0; i < terrain.contribution_count; ++i)
        if (std::strstr(terrain.contributions[i].name, name)) return terrain.contributions[i].cells;
    return 0;
}

void TestNarrowFeatureAndTransform() {
    Fixture f = MakeFixture(false, false);
    WorldShape shape;
    MeshShape base;
    base.name = "Placement-00";
    base.type = "TerrainPlacement";
    base.texture = "Map\\test\\base.bmp";
    base.quad = true;
    shape.meshes.push_back(base);
    MeshShape strip;
    strip.name = "Strip-00";
    strip.type = "CTerrainObj";
    strip.texture = "Map\\test\\overlay.bmp";
    strip.unused = "Map\\test\\grass.bmp";
    strip.second_surface = true;
    strip.quad = true;
    strip.size = 12;
    strip.depth = 0.9f;
    strip.rz = 1.5707963f;
    strip.scale = 1.25f;
    strip.x = 7.375f;
    strip.y = 2.5f;
    shape.meshes.push_back(strip);
    f.world = fixtures::MakeWorld(shape);
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    CHECK(At(t, 5, 10) == 0xFF404040u && At(t, 9, 10) == 0xFF404040u);
    CHECK(At(t, 6.9f, 2) == 0xFF404040u && At(t, 6.9f, 19) == 0xFF404040u);
    CHECK(Coverage(t, "overlay.bmp") > 8 && Coverage(t, "grass.bmp") > 8);
    CHECK(!Near(At(t, 6.9f, 4), At(t, 6.9f, 15)));
    CHECK(Coverage(t, "base.bmp") > 500 && Coverage(t, "fallback") == 0);
    minimap_terrain_free(&t);
    f.source.max_side = 10;
    CHECK(Build(f, &t) && t.cols == 10 && t.rows == 10);
    CHECK(Coverage(t, "overlay.bmp") > 0 && Coverage(t, "grass.bmp") > 0);
    minimap_terrain_free(&t);
}

void TestPaletteAnd16Bit() {
    Fixture f = MakeFixture(false, false);
    const auto first = 32u + 16u + 256u * 4u;
    jpt_texture_set_t* set = jpt_texture_set_open((const uint8_t*)f.pid.data(), f.pid.size());
    uint32_t colours[256];
    unsigned count = 0;
    CHECK(set && jpt_texture_set_palette(set, 0, colours, 256, &count));
    CHECK(count == 256 && colours[0] == 0xFF00FF && colours[1] == 0xF8F8F8 && colours[255] == 0x202020);
    jpt_texture_set_close(set);

    const size_t overlay = first + 5 * 56;
    const auto put = [&f](size_t offset, uint32_t value) { f.pid.replace(offset, 4, fixtures::U32(value)); };
    put(overlay + 4, (uint32_t)f.swp.size());
    put(overlay + 8, 2);
    put(overlay + 12, 2);
    put(overlay + 16, 8);
    put(overlay + 20, 16);
    put(overlay + 32, 16);
    for (int y = 0; y < 2; ++y) f.swp += fixtures::U32(0x50045004) + fixtures::U32(0xFFFFFFFF);
    minimap_terrain_t t{};
    CHECK(Build(f, &t) && t.missing == 0);
    CHECK(At(t, 2, 2) == 0xFFFF0000 && Coverage(t, "overlay.bmp") > 20);
    minimap_terrain_free(&t);

    put(overlay + 4, (uint32_t)f.swp.size());
    put(overlay + 32, 1);
    for (int y = 0; y < 2; ++y) f.swp += fixtures::U32(0x50045004) + fixtures::U32(0xFFFFFFFF);
    CHECK(Build(f, &t) && t.missing == 0);
    CHECK(At(t, 2, 2) == 0xFFFF0000 && Coverage(t, "overlay.bmp") > 20);
    minimap_terrain_free(&t);

    put(overlay + 4, (uint32_t)f.swp.size());
    put(overlay + 32, 16);
    for (int y = 0; y < 2; ++y) f.swp += fixtures::U32(0x53FF5004) + fixtures::U32(0xFFFFFFFF);
    CHECK(Build(f, &t) && t.missing == 0);
    CHECK(At(t, 2, 2) == 0xFFFF0000 && Coverage(t, "overlay.bmp") > 20);
    minimap_terrain_free(&t);

    put(overlay + 4, (uint32_t)f.swp.size());
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            f.swp += fixtures::U32(y == 0 && x == 0 ? 0x00000000u : 0x50045004u) + fixtures::U32(0xFFFFFFFF);
    CHECK(Build(f, &t) && t.missing == 0);
    CHECK(At(t, 1, 1) != 0xFFFF0000 && At(t, 3, 3) == 0xFFFF0000 && Coverage(t, "overlay.bmp") > 5);
    minimap_terrain_free(&t);

    put(overlay + 4, (uint32_t)f.swp.size());
    put(overlay + 40, 0xFFFFFFFFu);
    for (int y = 0; y < 2; ++y) f.swp += fixtures::U32(0x800F800F) + fixtures::U32(0xFFFFFFFF);
    CHECK(Build(f, &t));
    CHECK(Near(At(t, 2, 2), 0xFF7474FC, 3));
    CHECK(Coverage(t, "overlay.bmp") > 10 && Coverage(t, "snow.bmp") > 40);
    minimap_terrain_free(&t);

    put(overlay + 4, (uint32_t)f.swp.size());
    put(overlay + 32, 16);
    put(overlay + 40, 0);
    put(32 + 4, 20);
    for (int y = 0; y < 2; ++y) f.swp += fixtures::U32(0x50045004) + fixtures::U32(0xFFFFFFFF);
    CHECK(Build(f, &t) && t.missing == 1);
    CHECK(Coverage(t, "overlay.bmp") == 0);
    minimap_terrain_free(&t);
}

void TestProjectedFootprint() {
    Fixture f;
    WorldShape shape;
    MeshShape floor;
    floor.name = "SDeck-00";
    floor.quad = true;
    floor.triangle_only = true;
    floor.size = 28;
    floor.scale = 2;
    floor.rz = 1.5707963f;
    floor.x = 100;
    floor.y = 60;
    shape.meshes.push_back(floor);
    MeshShape rock;
    rock.name = "SRock-00";
    rock.x = 180;
    rock.y = 100;
    shape.meshes.push_back(rock);
    MeshShape submerged;
    submerged.name = "SSurface-00";
    submerged.quad = true;
    submerged.visible = false;
    submerged.x = 65;
    submerged.y = 65;
    submerged.size = 95;
    shape.meshes.push_back(submerged);
    f.world = fixtures::MakeWorld(shape);
    jpt_groff_t* world = Open(f);
    CHECK(world != nullptr);
    if (!world) return;
    const auto guide = jpt::BuildLevelGuide(world);
    CHECK(guide.landmarks.size() == 1);
    const auto found = std::find_if(guide.landmarks.begin(), guide.landmarks.end(), [](const auto& landmark) {
        return landmark.x[2] == landmark.x[3] && landmark.y[2] == landmark.y[3];
    });
    CHECK(found != guide.landmarks.end());
    if (found != guide.landmarks.end()) {
        const auto& l = *found;
        float x[4], y[4];
        for (int i = 0; i < 4; ++i) x[i] = (float)l.x[i], y[i] = (float)l.y[i];
        CHECK(InsideQuad(90, 90, x, y) && !InsideQuad(110, 16, x, y) && !InsideQuad(145, 50, x, y));
    }
    jpt_groff_close(world);
}

void TestGuideRotationAndWalls() {
    Fixture f;
    WorldShape shape;
    MeshShape floor;
    floor.name = "SDeckMixed-00";
    floor.quad = true;
    floor.triangle_only = true;
    floor.size = 10;
    floor.scale = 2;
    floor.x = 100;
    floor.y = 60;
    floor.rx = 0.31f;
    floor.ry = -0.73f;
    floor.rz = 1.17f;
    shape.meshes.push_back(floor);
    MeshShape wall_a;
    wall_a.name = "FTownWall03-00";
    wall_a.quad = true;
    wall_a.size = 8;
    wall_a.depth = 2;
    wall_a.x = 0;
    wall_a.y = 0;
    shape.meshes.push_back(wall_a);
    MeshShape wall_b = wall_a;
    wall_b.name = "FTownWall03-01";
    wall_b.x = 8;
    shape.meshes.push_back(wall_b);
    f.world = fixtures::MakeWorld(shape);
    jpt_groff_t* world = Open(f);
    CHECK(world != nullptr);
    if (!world) return;
    const auto guide = jpt::BuildLevelGuide(world);
    const auto footprint = std::find_if(guide.landmarks.begin(), guide.landmarks.end(), [](const auto& landmark) {
        return landmark.kind == 4;
    });
    CHECK(footprint != guide.landmarks.end());
    if (footprint != guide.landmarks.end()) {
        const double rx = 0.31, ry = -0.73, rz = 1.17;
        const double cx = std::cos(rx), sx = std::sin(rx), cy = std::cos(ry), sy = std::sin(ry), cz = std::cos(rz), sz = std::sin(rz);
        const double m[3][3] = {
            { cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx },
            { sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx },
            { -sy, cy * sx, cy * cx }
        };
        const double local[3][3] = { { 0, 0, 1 }, { 20, 0, 1 }, { 20, 20, 1 } };
        for (int k = 0; k < 3; ++k) {
            const double ex = 100.0 + m[0][0] * local[k][0] + m[0][1] * local[k][1] + m[0][2] * local[k][2];
            const double ey = 60.0 + m[1][0] * local[k][0] + m[1][1] * local[k][1] + m[1][2] * local[k][2];
            int matched = 0;
            for (int j = 0; j < 3; ++j)
                if (std::fabs(footprint->x[j] - ex) <= 0.06 && std::fabs(footprint->y[j] - ey) <= 0.06) matched = 1;
            CHECK(matched);
        }
    }
    const auto wall = std::find_if(guide.landmarks.begin(), guide.landmarks.end(), [](const auto& landmark) {
        return landmark.kind == 1 && std::fabs(landmark.x[0] - 0.0) < 0.05 && std::fabs(landmark.x[1] - 16.0) < 0.05;
    });
    CHECK(wall != guide.landmarks.end());
    CHECK(std::count_if(guide.landmarks.begin(), guide.landmarks.end(), [](const auto& landmark) { return landmark.kind == 1; }) == 1);
    jpt_groff_close(world);
}

void TestTerrainDrawBounds() {
    minimap_terrain_t terrain{};
    terrain.min_x = -800, terrain.min_y = -800, terrain.max_x = 800, terrain.max_y = 800;
    minimap_frame_t frame;
    minimap_point_t points[MM_CLIP_MAX];
    minimap_frame(&frame, 160, 160, 135, 0, 0, MM_ZOOM);
    CHECK(minimap_terrain_polygon(&frame, &terrain, points) == MM_CLIP_SIDES);
    frame.player_x = -780;
    minimap_face(&frame, 45);
    const int count = minimap_terrain_polygon(&frame, &terrain, points);
    CHECK(count > 3 && count < MM_CLIP_SIDES);
    for (int i = 0; i < count; ++i) {
        const float right = (points[i].x - frame.cx) / frame.scale;
        const float ahead = (frame.cy - points[i].y) / frame.scale;
        CHECK(frame.player_x + right * frame.up_y + ahead * frame.up_x >= terrain.min_x - 0.01f);
    }
    frame.player_x = -1200;
    CHECK(minimap_terrain_polygon(&frame, &terrain, points) == 0);
    if (std::getenv("JPT_MINIMAP_PREVIEW")) {
        frame.player_x = 0;
        const auto started = std::chrono::steady_clock::now();
        int vertices = 0;
        for (int i = 0; i < 10000; ++i) vertices += minimap_terrain_polygon(&frame, &terrain, points);
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
        std::printf("HUD terrain geometry: %lld ns/frame on average, %d vertices, %d triangles\n", (long long)(ns / 10000),
                    vertices / 10000, vertices / 10000 - 2);
    }
}

void TestTransparentHole() {
    Fixture f = MakeFixture(true, false);
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    const uint32_t hole = At(t, 1, 1);
    const uint32_t covered = At(t, 3, 3);
    CHECK((covered >> 16 & 0xFF) > 200 && (covered >> 8 & 0xFF) < 80 && (covered & 0xFF) < 80);
    CHECK((hole >> 16 & 0xFF) > 200 && (hole >> 8 & 0xFF) > 200 && (hole & 0xFF) > 200);
    minimap_terrain_free(&t);
}

void TestMissingMedium() {
    Fixture f = MakeFixture(false, true);
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    CHECK(t.missing >= 1 && t.cells);
    const uint32_t snow = At(t, 5, 5);
    CHECK((snow >> 16 & 0xFF) > 20 && (snow >> 16 & 0xFF) < 110);
    minimap_terrain_free(&t);
}

void TestBoundsAndWater() {
    Fixture f = MakeFixture(false, false);
    for (minimap_run_t& run : f.runs)
        if (run.row < 2) run.kind = MM_KIND_WATER;
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    CHECK((At(t, 5, 1) >> 24) != 0);
    CHECK((At(t, 5, 19) >> 24) == 0);
    CHECK(At(t, -0.01f, 5) == 0 && At(t, 20, 5) == 0);
    minimap_terrain_free(&t);
}

void SetKinds(Fixture& f, const std::vector<uint8_t>& kinds) {
    f.runs.clear();
    for (int r = 0; r < 20; r++)
        for (int c = 0; c < 20;) {
            const uint8_t kind = kinds[(std::size_t)r * 20 + c];
            int end = c + 1;
            while (end < 20 && kinds[(std::size_t)r * 20 + end] == kind) end++;
            if (kind) f.runs.push_back({(uint16_t)c, (uint16_t)(end - c), (uint8_t)r, kind});
            c = end;
        }
    f.map.runs = f.runs.data();
    f.map.count = (uint16_t)f.runs.size();
}

void FillKinds(std::vector<uint8_t>& kinds, int c0, int r0, int c1, int r1, uint8_t kind) {
    for (int r = r0; r <= r1; r++)
        for (int c = c0; c <= c1; c++) kinds[(std::size_t)r * 20 + c] = kind;
}

void TestEnclosedGaps() {
    std::vector<uint8_t> kinds(400, MM_KIND_LAND);
    FillKinds(kinds, 2, 8, 4, 10, 0);
    FillKinds(kinds, 7, 4, 18, 16, 0);
    FillKinds(kinds, 17, 0, 19, 2, 0);
    FillKinds(kinds, 2, 15, 4, 17, 0);
    kinds[16 * 20 + 5] = MM_KIND_WATER;
    Fixture f = MakeFixture(false, false);
    SetKinds(f, kinds);
    minimap_terrain_t t{};
    CHECK(Build(f, &t));
    CHECK((At(t, 3.5f, 10.5f) >> 24) == 255);
    CHECK((At(t, 12.5f, 9.5f) >> 24) == 0);
    CHECK((At(t, 18.5f, 18.5f) >> 24) == 0);
    CHECK((At(t, 3.5f, 3.5f) >> 24) == 0);
    minimap_terrain_free(&t);
}

void TestFallbacks() {
    Fixture f = MakeFixture(false, false);
    minimap_terrain_t t{};
    f.pid.resize(8);
    CHECK(!Build(f, &t) && !t.cells && t.note[0]);
    CHECK(minimap_terrain_get("TEST") == NULL);
    f = MakeFixture(false, false);
    f.swp.resize(4);
    CHECK(!Build(f, &t) && !t.cells);
    f = MakeFixture(false, false);
    f.map.cols = MM_TERRAIN_COLS_MAX + 1;
    CHECK(!Build(f, &t) && !t.cells);
}

void TestDeterminism() {
    Fixture f = MakeFixture(false, false);
    minimap_terrain_t a{}, b{};
    CHECK(Build(f, &a) && Build(f, &b));
    CHECK(a.cols == b.cols && a.rows == b.rows && std::memcmp(a.cells, b.cells, (size_t)a.cols * a.rows * 4) == 0);
    if (a.cells)
        std::printf("terrain fixture ARGB CRC32: %08x\n", jpt_crc32(0, a.cells, (size_t)a.cols * a.rows * sizeof *a.cells));
    minimap_terrain_free(&a);
    minimap_terrain_free(&b);
}

static minimap_bounds_t g_source_bounds;
static minimap_level_map_t g_source_map;
static minimap_run_t g_source_runs[64];
static char g_source_level[16] = "TEST";
static int g_guide_ready = 1;
static int g_source_calls = 0;
static int test_source(const char* level, const minimap_bounds_t** bounds, const minimap_level_map_t** map) {
    g_source_calls++;
    if (!level || _stricmp(level, g_source_level)) return 0;
    if (!g_guide_ready) {
        *bounds = NULL;
        *map = NULL;
        return 1;
    }
    *bounds = &g_source_bounds;
    *map = &g_source_map;
    return 1;
}

static std::string Spz(const std::string& raw) {
    std::string out;
    out += fixtures::U32(uint32_t(raw.size()));
    for (size_t at = 0; at < raw.size(); at += 8) {
        out += (char)-1;
        out.append(raw, at, std::min<size_t>(8, raw.size() - at));
    }
    return out;
}

static std::string s_base_picture, s_snow_picture;
static int test_texhw(void* user, const char* texture, char* path, size_t cap) {
    const std::string* picture = nullptr;
    (void)user;
    if (std::strstr(texture, "base")) picture = &s_base_picture;
    else if (std::strstr(texture, "snow")) picture = &s_snow_picture;
    if (!picture || picture->empty()) return 0;
    std::snprintf(path, cap, "%s", picture->c_str());
    return 1;
}

void TestTexhw() {
    Fixture f = MakeFixture(false, true);
    const TestDirectory scratch("texhw");
    const auto& dir = scratch.path;
    uint8_t bmp[4096];
    size_t size = fx_bmp(bmp, 4, 4, 24, 0x00202020);
    {
        std::ofstream file(dir / "base.bmp", std::ios::binary);
        file.write((const char*)bmp, (std::streamsize)size);
    }
    size = fx_bmp(bmp, 4, 4, 24, 0x00F8F8F8);
    {
        std::ofstream file(dir / "snow.bmp", std::ios::binary);
        file.write((const char*)bmp, (std::streamsize)size);
    }
    s_base_picture = (dir / "base.bmp").string();
    s_snow_picture = (dir / "snow.bmp").string();
    minimap_terrain_t t{};
    jpt_groff_t* g = Open(f);
    CHECK(g != nullptr);
    if (g) {
        CHECK(minimap_terrain_build(g, NULL, 0, NULL, 0, &f.bounds, &f.map, &f.source, test_texhw, nullptr, &t));
        CHECK(t.cells && t.materials >= 2 && t.missing >= 1);
        const uint32_t snow = At(t, 7, 7), base = At(t, 13, 7);
        CHECK((snow >> 16 & 0xFF) > 200 && (snow >> 8 & 0xFF) > 200 && (snow & 0xFF) > 200);
        CHECK((base >> 16 & 0xFF) < 80 && (base >> 8 & 0xFF) < 80 && (base & 0xFF) < 80);
        minimap_terrain_free(&t);
    }
    jpt_groff_close(g);
    s_base_picture.clear();
    s_snow_picture.clear();
}

void TestHook() {
    Fixture f = MakeFixture(false, false);
    std::error_code ec;
    const TestDirectory scratch("hook");
    const auto& dir = scratch.path;
    std::filesystem::create_directories(dir / "cache", ec);
    {
        std::ofstream file(dir / "be.grf", std::ios::binary);
        file.write(f.world.data(), (std::streamsize)f.world.size());
    }
    {
        std::ofstream file(dir / "be-130.pid", std::ios::binary);
        file.write(f.pid.data(), (std::streamsize)f.pid.size());
    }
    {
        const std::string spz = Spz(f.swp);
        std::ofstream file(dir / "be-130.spz", std::ios::binary);
        file.write(spz.data(), (std::streamsize)spz.size());
    }
    static std::string folder;
    folder = dir.string();
    jpt_custom_level_set_game([](const char* relative, char* out, size_t cap) -> int {
        const std::string path = folder + "/" + relative;
        if (!std::filesystem::is_regular_file(path)) return 0;
        std::snprintf(out, cap, "%s", path.c_str());
        return 1;
    });
    g_source_bounds = f.bounds;
    g_source_map = f.map;
    std::memcpy(g_source_runs, f.runs.data(), f.runs.size() * sizeof *g_source_runs);
    g_source_map.runs = g_source_runs;
    std::snprintf(g_source_level, sizeof g_source_level, "BE");
    minimap_set_source(test_source);
    minimap_terrain_configure(1);
    minimap_terrain_set_cache_dir((dir / "cache").string().c_str());
    jpt_level_world_set_loaded(minimap_terrain_world_loaded);
    jpt_session_set_level_ready(minimap_terrain_level_ready);
    jpt_session_info_t info{};
    info.kind = JPT_SESSION_CAMPAIGN;
    jpt_session_begin(&info);
    jpt_session_level_begin(JPT_REASON_NEW_GAME, "BE.SCN", JPT_SOURCE_RETAIL);
    std::vector<uint8_t> bytes(f.world.begin(), f.world.end());
    jpt_level_world_t prepared{};
    const std::string world = (dir / "be.grf").string();
    jpt_level_world_prepare(world.c_str(), bytes.data(), bytes.size(), &prepared);
    jpt_session_level_end(1, 0);
    const minimap_terrain_t* terrain = minimap_terrain_get("BE");
    CHECK(terrain && terrain->cells && terrain->cache == 2);
    CHECK(terrain && terrain->materials >= 2);
    jpt_level_world_set_loaded(nullptr);
    jpt_session_set_level_ready(nullptr);
    jpt_session_end();
    jpt_level_world_forget();
    minimap_terrain_reset();
    minimap_terrain_configure(0);
    minimap_set_source(nullptr);
    jpt_custom_level_set_game(nullptr);
}

void TestCache() {
    Fixture f = MakeFixture(false, false);
    std::error_code ec;
    const TestDirectory scratch("cache");
    const auto& dir = scratch.path;
    std::filesystem::create_directories(dir / "cache", ec);
    {
        std::ofstream file(dir / "test.grf", std::ios::binary);
        file.write(f.world.data(), (std::streamsize)f.world.size());
    }
    {
        std::ofstream file(dir / "test-130.pid", std::ios::binary);
        file.write(f.pid.data(), (std::streamsize)f.pid.size());
    }
    {
        const std::string spz = Spz(f.swp);
        std::ofstream file(dir / "test-130.spz", std::ios::binary);
        file.write(spz.data(), (std::streamsize)spz.size());
    }
    g_source_bounds = f.bounds;
    g_source_map = f.map;
    std::memcpy(g_source_runs, f.runs.data(), f.runs.size() * sizeof *g_source_runs);
    g_source_map.runs = g_source_runs;
    std::snprintf(g_source_level, sizeof g_source_level, "TEST");
    minimap_set_source(test_source);
    const std::string data = dir.string();
    /* The finder needs the folder: a plain function pointer has no capture, so the folder is a file-scope string. */
    static std::string folder;
    folder = data;
    jpt_custom_level_set_game([](const char* relative, char* out, size_t cap) -> int {
        const std::string path = folder + "/" + relative;
        if (!std::filesystem::is_regular_file(path)) return 0;
        std::snprintf(out, cap, "%s", path.c_str());
        return 1;
    });
    minimap_terrain_configure(1);
    minimap_terrain_set_cache_dir((dir / "cache").string().c_str());

    size_t size = 0;
    uint8_t* bytes = jpt_level_world_load((dir / "test.grf").string().c_str(), &size);
    char problem[256];
    jpt_groff_t* g = bytes ? jpt_groff_open("test.grf", bytes, size, problem, sizeof problem) : nullptr;
    CHECK(g != nullptr);
    if (g) {
        minimap_terrain_reset();
        minimap_terrain_level("TEST", "TEST", (dir / "test.grf").string().c_str(), g, bytes, size);
        const minimap_terrain_t* terrain = minimap_terrain_get("TEST");
        CHECK(terrain && terrain->cells && terrain->cache == 2);
        const uint32_t snow = terrain ? At(*terrain, 5, 5) : 0;
        CHECK((snow >> 16 & 0xFF) > 200);

        minimap_terrain_level("TEST", "TEST", (dir / "test.grf").string().c_str(), g, bytes, size);
        terrain = minimap_terrain_get("TEST");
        CHECK(terrain && terrain->cache == 1);

        const auto saved = std::filesystem::directory_iterator(dir / "cache" / "minimap")->path();
        {
            std::fstream header(saved, std::ios::binary | std::ios::in | std::ios::out);
            const std::string old_version = fixtures::U32(MM_TERRAIN_VERSION - 1);
            header.seekp(4);
            header.write(old_version.data(), 4);
            CHECK(header.good());
        }
        minimap_terrain_level("TEST", "TEST", (dir / "test.grf").string().c_str(), g, bytes, size);
        terrain = minimap_terrain_get("TEST");
        CHECK(terrain && terrain->cache == 2);

        /* The texture set changed: the cache must not be used. */
        {
            std::string changed = f.pid;
            const uint32_t blue = 0x0000FF;
            for (int i = 1; i <= 4; ++i) std::memcpy(&changed[32 + 12 + 4 * i], &blue, 4);
            std::ofstream file(dir / "test-130.pid", std::ios::binary | std::ios::trunc);
            file.write(changed.data(), (std::streamsize)changed.size());
        }
        minimap_terrain_level("TEST", "TEST", (dir / "test.grf").string().c_str(), g, bytes, size);
        terrain = minimap_terrain_get("TEST");
        CHECK(terrain && terrain->cache == 2);
        const uint32_t changed = terrain ? At(*terrain, 4.5f, 4.5f) : 0;
        CHECK((changed & 0xFF) > 200 && (changed >> 16 & 0xFF) < 40);

        const uint16_t runs = g_source_map.count;
        g_source_map.count--;
        minimap_terrain_level("TEST", "TEST", (dir / "test.grf").string().c_str(), g, bytes, size);
        terrain = minimap_terrain_get("TEST");
        CHECK(terrain && terrain->cache == 2);
        g_source_map.count = runs;
    }
    jpt_groff_close(g);
    std::free(bytes);
    minimap_terrain_reset();
    minimap_terrain_configure(0);
    minimap_set_source(nullptr);
    jpt_custom_level_set_game(nullptr);
}

static uint32_t SnowAt(const Fixture& f, const std::filesystem::path& dir, const char* level) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    {
        std::ofstream file(dir / "be.grf", std::ios::binary);
        file.write(f.world.data(), (std::streamsize)f.world.size());
    }
    {
        std::ofstream file(dir / "be-130.pid", std::ios::binary);
        file.write(f.pid.data(), (std::streamsize)f.pid.size());
    }
    {
        const std::string spz = Spz(f.swp);
        std::ofstream file(dir / "be-130.spz", std::ios::binary);
        file.write(spz.data(), (std::streamsize)spz.size());
    }
    static std::string folder;
    folder = dir.string();
    jpt_custom_level_set_game([](const char* relative, char* out, size_t cap) -> int {
        const std::string path = folder + "/" + relative;
        if (!std::filesystem::is_regular_file(path)) return 0;
        std::snprintf(out, cap, "%s", path.c_str());
        return 1;
    });
    const std::filesystem::path world = dir / "be.grf";
    size_t size = 0;
    uint8_t* bytes = jpt_level_world_load(world.string().c_str(), &size);
    char problem[256];
    jpt_groff_t* g = bytes ? jpt_groff_open("be.grf", bytes, size, problem, sizeof problem) : nullptr;
    uint32_t colour = 0;
    if (g) {
        minimap_terrain_level(level, level, world.string().c_str(), g, bytes, size);
        const minimap_terrain_t* terrain = minimap_terrain_get(level);
        if (terrain) colour = At(*terrain, 4.5f, 4.5f);
    }
    jpt_groff_close(g);
    std::free(bytes);
    return colour;
}

void TestPackageIsolation() {
    Fixture a = MakeFixture(false, false), b = a;
    const uint32_t blue = 0x0000FF;
    for (int i = 1; i <= 4; ++i) std::memcpy(&b.pid[32 + 12 + 4 * i], &blue, 4);
    const TestDirectory scratch("packages");
    const auto& dir = scratch.path;
    std::error_code ec;
    std::filesystem::create_directories(dir / "cache", ec);
    minimap_terrain_configure(1);
    minimap_terrain_set_cache_dir((dir / "cache").string().c_str());
    g_source_bounds = a.bounds;
    g_source_map = a.map;
    std::memcpy(g_source_runs, a.runs.data(), a.runs.size() * sizeof *g_source_runs);
    g_source_map.runs = g_source_runs;
    std::snprintf(g_source_level, sizeof g_source_level, "BE");
    minimap_set_source(test_source);
    const uint32_t first = SnowAt(a, dir / "package_a", "BE");
    const uint32_t second = SnowAt(b, dir / "package_b", "BE");
    CHECK((first >> 16 & 0xFF) > 200 && (first & 0xFF) > 200);
    CHECK((second & 0xFF) > 200 && (second >> 16 & 0xFF) < 40);
    CHECK(!Near(first, second, 20));
    minimap_terrain_reset();
    minimap_terrain_configure(0);
    minimap_set_source(nullptr);
    jpt_custom_level_set_game(nullptr);
}

void TestDeferred() {
    Fixture f = MakeFixture(false, false);
    std::error_code ec;
    const TestDirectory scratch("deferred");
    const auto& dir = scratch.path;
    std::filesystem::create_directories(dir / "cache", ec);
    {
        std::ofstream file(dir / "be.grf", std::ios::binary);
        file.write(f.world.data(), (std::streamsize)f.world.size());
    }
    {
        std::ofstream file(dir / "be-130.pid", std::ios::binary);
        file.write(f.pid.data(), (std::streamsize)f.pid.size());
    }
    {
        const std::string spz = Spz(f.swp);
        std::ofstream file(dir / "be-130.spz", std::ios::binary);
        file.write(spz.data(), (std::streamsize)spz.size());
    }
    static std::string folder;
    folder = dir.string();
    jpt_custom_level_set_game([](const char* relative, char* out, size_t cap) -> int {
        const std::string path = folder + "/" + relative;
        if (!std::filesystem::is_regular_file(path)) return 0;
        std::snprintf(out, cap, "%s", path.c_str());
        return 1;
    });
    g_source_bounds = f.bounds;
    g_source_map = f.map;
    std::memcpy(g_source_runs, f.runs.data(), f.runs.size() * sizeof *g_source_runs);
    g_source_map.runs = g_source_runs;
    std::snprintf(g_source_level, sizeof g_source_level, "BE");
    minimap_set_source(test_source);
    minimap_terrain_configure(1);
    minimap_terrain_set_cache_dir((dir / "cache").string().c_str());
    jpt_level_world_set_loaded(minimap_terrain_world_loaded);
    jpt_session_set_level_ready(minimap_terrain_level_ready);
    jpt_session_info_t info{};
    info.kind = JPT_SESSION_CAMPAIGN;
    jpt_session_begin(&info);
    jpt_session_level_begin(JPT_REASON_NEW_GAME, "BE.SCN", JPT_SOURCE_RETAIL);
    std::vector<uint8_t> bytes(f.world.begin(), f.world.end());
    jpt_level_world_t prepared{};
    const std::string world = (dir / "be.grf").string();
    g_guide_ready = 0;
    jpt_level_world_prepare(world.c_str(), bytes.data(), bytes.size(), &prepared);
    std::fill(bytes.begin(), bytes.end(), uint8_t{0});
    const int before = g_source_calls;
    CHECK(minimap_terrain_get("BE") == nullptr);
    CHECK(minimap_terrain_get("be") == nullptr);
    CHECK(g_source_calls == before);
    g_guide_ready = 1;
    CHECK(minimap_terrain_get("be") == nullptr);
    jpt_session_level_end(1, 0);
    const minimap_terrain_t* terrain = minimap_terrain_get("BE");
    CHECK(terrain && terrain->cells && terrain->cache == 2);
    CHECK(g_source_calls == before + 1);
    const minimap_terrain_t* again = minimap_terrain_get("be");
    CHECK(again == terrain);
    CHECK(terrain && ((At(*terrain, 4.5f, 4.5f) >> 16) & 255u) > 200);
    const unsigned serial = terrain ? terrain->serial : 0;
    jpt_session_level_begin(JPT_REASON_RESTART, "be.scn", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    terrain = minimap_terrain_get("BE");
    CHECK(terrain && terrain->serial == serial && g_source_calls == before + 1);
    jpt_session_level_begin(JPT_REASON_LOAD_SAVE, "BE.SCN", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    CHECK(minimap_terrain_get("BE") == terrain);
    jpt_session_level_begin(JPT_REASON_TRANSITION, "JR.SCN", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    CHECK(!minimap_terrain_get("BE") && !minimap_terrain_get("JR"));
    jpt_level_world_set_loaded(nullptr);
    jpt_session_set_level_ready(nullptr);
    jpt_session_end();
    jpt_level_world_forget();
    minimap_terrain_reset();
    minimap_terrain_configure(0);
    minimap_set_source(nullptr);
    jpt_custom_level_set_game(nullptr);
}

void CheckGapCoverage(const char* level, const minimap_terrain_t& terrain, const minimap_level_map_t& map) {
    const int cols = map.cols, rows = map.rows;
    std::vector<uint8_t> kind((std::size_t)cols * rows, 0), seen((std::size_t)cols * rows, 0);
    for (int i = 0; i < map.count; i++)
        for (int c = map.runs[i].start; c < map.runs[i].start + map.runs[i].len && c < cols; c++)
            kind[(std::size_t)map.runs[i].row * cols + c] = map.runs[i].kind;
    const float span_x = terrain.max_x - terrain.min_x, span_y = terrain.max_y - terrain.min_y;
    int filled = 0, unpainted = 0;
    for (int start = 0; start < cols * rows; start++) {
        if (kind[start] != 0 || seen[start]) continue;
        std::vector<int> cells{start};
        bool open = false;
        seen[start] = 1;
        for (std::size_t head = 0; head < cells.size(); head++) {
            const int c = cells[head] % cols, r = cells[head] / cols;
            if (!c || !r || c == cols - 1 || r == rows - 1) open = true;
            const int next[4][2] = {{c - 1, r}, {c + 1, r}, {c, r - 1}, {c, r + 1}};
            for (const auto& n : next) {
                if (n[0] < 0 || n[1] < 0 || n[0] >= cols || n[1] >= rows) continue;
                const int i = n[1] * cols + n[0];
                if (kind[i] == MM_KIND_WATER) open = true;
                else if (!kind[i] && !seen[i]) seen[i] = 1, cells.push_back(i);
            }
        }
        if (open || cells.size() > 150) continue;
        for (int i : cells) {
            const int c = i % cols, r = i / cols;
            bool inside = true;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    const int x = c + dx, y = r + dy;
                    inside = inside && x >= 0 && y >= 0 && x < cols && y < rows && (kind[(std::size_t)y * cols + x] == MM_KIND_LAND || std::find(cells.begin(), cells.end(), y * cols + x) != cells.end());
                }
            if (!inside) continue;
            filled++;
            if ((At(terrain, terrain.min_x + ((float)c + 0.5f) * span_x / cols, terrain.max_y - ((float)r + 0.5f) * span_y / rows) >> 24) != 255) unpainted++;
        }
    }
    std::printf("%s: %d interior cells of enclosed map gaps, %d unpainted\n", level, filled, unpainted);
    CHECK(unpainted == 0);
}

void TestRetail() {
    const std::string root = JPT_SOURCE_DIR;
    const std::string data = root + "/game/data";
    if (!std::filesystem::is_directory(data)) {
        std::printf("retail data not installed: the campaign check is skipped\n");
        return;
    }
#ifndef _WIN32
    /* A repository on a Windows drive is read through 9p, which makes 50 to 100 MB swap files take minutes; the full check
     * is still there for a native Linux folder or an explicit run. */
    if (!std::getenv("JPT_MINIMAP_RETAIL_SLOW") && root.rfind("/mnt/", 0) == 0) {
        std::printf("retail data on a 9p mount: the campaign check is skipped (set JPT_MINIMAP_RETAIL_SLOW=1 to run it)\n");
        return;
    }
#endif
    static std::string s_data;
    s_data = data;
    jpt_custom_level_set_game([](const char* relative, char* out, size_t cap) -> int {
        const std::string path = s_data + "/" + relative;
        if (!std::filesystem::is_regular_file(path)) return 0;
        std::snprintf(out, cap, "%s", path.c_str());
        return 1;
    });
    std::error_code ec;
    const TestDirectory scratch("test");
    const auto& cache = scratch.path;
    std::filesystem::create_directories(cache, ec);
    minimap_terrain_configure(1);
    minimap_terrain_set_cache_dir(cache.string().c_str());
    const char* levels[] = {"BE", "JR", "IJ", "IT", "LAB", "SUM"};
    const bool all = std::getenv("JPT_MINIMAP_ALL_LEVELS") != nullptr;
    const bool review = std::getenv("JPT_MINIMAP_PREVIEW") != nullptr;
    const char* size_override = std::getenv("JPT_MINIMAP_PREVIEW_SIDE");
    minimap_terrain_set_review(review, size_override ? std::atoi(size_override) : 0);
    for (const char* level : levels) {
        if (!all && std::strcmp(level, "BE") && std::strcmp(level, "JR")) continue;
        std::string world_path;
        std::string want = std::string(level) + ".grf";
        for (char& c : want) c = (char)tolower((unsigned char)c);
        for (const auto& entry : std::filesystem::directory_iterator(data)) {
            const std::string name = entry.path().filename().string();
            std::string lower = name;
            for (char& c : lower) c = (char)tolower((unsigned char)c);
            if (lower == want) world_path = entry.path().string();
        }
        if (world_path.empty()) {
            std::printf("%s: its world is not installed, skipped\n", level);
            continue;
        }
        size_t size = 0;
        uint8_t* bytes = jpt_level_world_load(world_path.c_str(), &size);
        char problem[256];
        jpt_groff_t* g = bytes ? jpt_groff_open(world_path.c_str(), bytes, size, problem, sizeof problem) : nullptr;
        CHECK(g != nullptr);
        if (g) {
            const auto generated_at = std::chrono::steady_clock::now();
            minimap_terrain_level(level, level, world_path.c_str(), g, bytes, size);
            const long long generated_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - generated_at).count();
            const minimap_terrain_t* terrain = minimap_terrain_get(level);
            CHECK(terrain && terrain->cells && terrain->cols > 0 && terrain->rows > 0);
            if (terrain && terrain->cells) {
                unsigned colours = 0;
                uint32_t seen[32] = {};
                for (int i = 0; i < terrain->cols * terrain->rows && colours < 32; i++) {
                    const uint32_t c = terrain->cells[i];
                    if (!(c >> 24)) continue;
                    int known = 0;
                    for (unsigned k = 0; k < colours; k++) known |= seen[k] == c;
                    if (!known) seen[colours++] = c;
                }
                CHECK(terrain->materials >= 1);
                CHECK(colours >= 8);
                if (const minimap_level_map_t* guide = minimap_retail_map(level)) CheckGapCoverage(level, *terrain, *guide);
                if (!std::strcmp(level, "JR")) {
                    const float plantation[][2] = {{-2286.3f, -50.6f}, {-2294.8f, 1.4f}, {-2332.8f, -125.1f}};
                    for (const auto& point : plantation) CHECK((At(*terrain, point[0], point[1]) >> 24) == 255);
                }
                std::printf("%s: %dx%d, %d materials, %d missing, %d triangles, %u colours, %lld ms, raster %zu bytes, cache %zu bytes\n", level, terrain->cols,
                            terrain->rows, terrain->materials, terrain->missing, terrain->triangles, colours, generated_ms,
                            (std::size_t)terrain->cols * terrain->rows * sizeof *terrain->cells, terrain->cache_bytes);
                if (const char* preview = std::getenv("JPT_MINIMAP_PREVIEW")) {
                    std::error_code preview_ec;
                    const minimap_level_map_t* map = minimap_retail_map(level);
                    std::filesystem::create_directories(preview, preview_ec);
                    if (map) WriteReviews(preview, level, *terrain, *map);
                }
                if (review || !std::strcmp(level, "BE")) {
                    const auto cache_at = std::chrono::steady_clock::now();
                    minimap_terrain_level(level, level, world_path.c_str(), g, bytes, size);
                    const long long cache_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - cache_at).count();
                    terrain = minimap_terrain_get(level);
                    CHECK(terrain && terrain->cache == 1);
                    std::printf("%s: generated %lld ms, cache hit %lld ms\n", level, generated_ms, cache_ms);
                }
            }
        }
        jpt_groff_close(g);
        std::free(bytes);
    }
    minimap_terrain_reset();
    minimap_terrain_configure(0);
    jpt_custom_level_set_game(nullptr);
}

static std::vector<uint8_t> ReadAll(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> bytes;
    if (!file) return bytes;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size > 0) {
        bytes.resize((std::size_t)size);
        file.read((char*)bytes.data(), size);
    }
    return bytes;
}

static uint32_t Le32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static float BeFloat(const uint8_t* p) {
    const uint32_t bits = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

struct PreviewGuide {
    minimap_bounds_t bounds{};
    minimap_level_map_t map{};
    std::vector<minimap_run_t> runs;
    std::vector<minimap_landmark_t> landmarks;
    std::vector<minimap_vehicle_t> vehicles;
};

static bool MakePreviewGuide(const jpt::LevelGuide& source, PreviewGuide& guide) {
    if (!source.map || source.cols < 1 || source.rows < 1 || source.runs.empty()) return false;
    guide.bounds.min_x = (float)source.min_x, guide.bounds.min_y = (float)source.min_y;
    guide.bounds.max_x = (float)source.max_x, guide.bounds.max_y = (float)source.max_y;
    guide.map.cols = (uint16_t)source.cols, guide.map.rows = (uint16_t)source.rows;
    for (const jpt::GuideRun& run : source.runs)
        guide.runs.push_back({(uint16_t)run.start, (uint16_t)run.length, (uint8_t)run.row, (uint8_t)run.kind});
    for (const jpt::GuideLandmark& landmark : source.landmarks) {
        minimap_landmark_t out{};
        out.kind = (uint8_t)landmark.kind;
        for (int k = 0; k < 4; k++) out.x[k] = (float)landmark.x[k], out.y[k] = (float)landmark.y[k];
        guide.landmarks.push_back(out);
    }
    for (const jpt::GuideVehicle& vehicle : source.vehicles)
        guide.vehicles.push_back({(float)vehicle.x, (float)vehicle.y, (float)vehicle.ax, (float)vehicle.ay, vehicle.size});
    guide.map.runs = guide.runs.data(), guide.map.count = (uint16_t)guide.runs.size();
    guide.map.landmarks = guide.landmarks.data(), guide.map.landmark_count = (uint16_t)guide.landmarks.size();
    guide.map.vehicles = guide.vehicles.data(), guide.map.vehicle_count = (uint16_t)guide.vehicles.size();
    return true;
}

void PreviewCustom() {
    const char* preview = std::getenv("JPT_MINIMAP_PREVIEW");
    const char* path = std::getenv("JPT_MINIMAP_CUSTOM_WORLD");
    if (!preview || !path) return;
    const std::filesystem::path world_path(path);
    const std::string key = world_path.stem().string();
    const auto data = world_path.parent_path();
    const auto pid = ReadAll((data / (key + "-130.pid")).string());
    const auto swp = ReadAll((data / (key + "-130.swp")).string());
    size_t size = 0;
    uint8_t* bytes = jpt_level_world_load(path, &size);
    char problem[256] = "";
    jpt_groff_t* world = bytes ? jpt_groff_open(path, bytes, size, problem, sizeof problem) : nullptr;
    CHECK(world && !pid.empty() && !swp.empty());
    if (world) {
        char terrain_file[256];
        jpt_groff_terrain_file(world, terrain_file, sizeof terrain_file);
        const auto wtd = ReadAll((data / (std::string(terrain_file) + ".wtd")).string());
        minimap_terrain_source_t source{};
        source.review = 1;
        const char* size_override = std::getenv("JPT_MINIMAP_PREVIEW_SIDE");
        if (size_override) source.max_side = std::atoi(size_override);
        if (wtd.size() >= 0x32 && (Le32(wtd.data() + 2) & 0xFFFFu) == 0x03E9u) {
            source.has_root = 1;
            source.root_min_x = BeFloat(wtd.data() + 0x22), source.root_min_y = BeFloat(wtd.data() + 0x26);
            source.root_max_x = source.root_min_x + BeFloat(wtd.data() + 0x2A);
            source.root_max_y = source.root_min_y + BeFloat(wtd.data() + 0x2E);
        }
        const jpt::LevelGuide level_guide = jpt::BuildLevelGuide(world);
        PreviewGuide guide;
        CHECK(MakePreviewGuide(level_guide, guide));
        minimap_terrain_t terrain{};
        const auto start = std::chrono::steady_clock::now();
        CHECK(minimap_terrain_build(world, pid.data(), pid.size(), swp.data(), swp.size(), &guide.bounds, &guide.map, &source,
                                    nullptr, nullptr, &terrain));
        const long long elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (terrain.cells) {
            unsigned projected = 0;
            for (const auto& landmark : guide.landmarks) projected += landmark.kind == MM_LM_FOOTPRINT;
            std::printf("%s: %dx%d, %d materials, %d missing, %d triangles, %lld ms, raster %zu bytes, %zu landmarks (%u projected)\n",
                        key.c_str(), terrain.cols, terrain.rows, terrain.materials, terrain.missing, terrain.triangles, elapsed,
                        (std::size_t)terrain.cols * terrain.rows * sizeof *terrain.cells, guide.landmarks.size(), projected);
            WriteReviews(preview, key.c_str(), terrain, guide.map);
        }
        minimap_terrain_free(&terrain);
    }
    jpt_groff_close(world);
    std::free(bytes);
}

} // namespace

int main() {
    TestMaterials();
    TestSpatialAndLayers();
    TestNarrowFeatureAndTransform();
    TestPaletteAnd16Bit();
    TestProjectedFootprint();
    TestGuideRotationAndWalls();
    TestTerrainDrawBounds();
    TestTransparentHole();
    TestMissingMedium();
    TestBoundsAndWater();
    TestEnclosedGaps();
    TestFallbacks();
    TestTexhw();
    TestDeterminism();
    TestCache();
    TestHook();
    TestDeferred();
    TestPackageIsolation();
    TestRetail();
    PreviewCustom();
    std::printf("%u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
