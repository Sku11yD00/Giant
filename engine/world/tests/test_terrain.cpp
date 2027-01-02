// The terrain: tiles by cell, the surface between samples, changes, text.
#include "giant/core/jobs.h"
#include "giant/world/scene.h"

#include "giant_test.h"

#include <bit>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

using namespace giant;
using namespace giant::world;

namespace {
bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// A tile whose height is a + b * i + c * j at sample (i, j) of `cell`, in
// whole-world sample numbers (so neighbouring tiles continue the slope).
Terrain::Heights slope(const Terrain& t, CellCoord cell, float a, float b, float c) {
    const i64 n = t.samples();
    Terrain::Heights h(static_cast<usize>(n * n));
    for (i64 j = 0; j < n; ++j) {
        for (i64 i = 0; i < n; ++i) {
            h[static_cast<usize>(j * n + i)] =
                a + b * static_cast<float>(cell.x * n + i) + c * static_cast<float>(cell.z * n + j);
        }
    }
    return h;
}

std::string load_error(const std::string& text) {
    Scene s;
    const auto e = load_scene(text, s);
    return e ? e->message : std::string();
}

// A scene file with one terrain tile of 8 samples a side, rows given.
std::string with_rows(const std::string& rows, const char* extra = "") {
    return std::string(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8,)") + extra +
           R"( "tiles": [{"cell": [0, 0], "heights": )" + rows + "}]}}";
}
std::string rows_of(const char* row, int count = 8) {
    std::string out = "[";
    for (int i = 0; i < count; ++i) out += std::string(i ? ", " : "") + "\"" + row + "\"";
    return out + "]";
}
} // namespace

GIANT_TEST("terrain: tiles by cell, sample spacing set only while empty") {
    Terrain t;
    GIANT_CHECK(t.empty() && t.samples() == k_default_terrain_samples && t.spacing() == 1.0);
    GIANT_CHECK(!t.set_samples(48) && !t.set_samples(4) && !t.set_samples(256)); // not a choice
    GIANT_CHECK(t.set_samples(16) && t.spacing() == 4.0);
    t.set({2, -3}, Terrain::Heights(16 * 16, 5.0f));
    GIANT_CHECK(t.size() == 1 && t.find({2, -3}) != nullptr && t.find({2, 3}) == nullptr);
    GIANT_CHECK(!t.set_samples(32) && t.samples() == 16); // has tiles
    GIANT_CHECK(t.set_samples(16));                       // the same is fine
    GIANT_CHECK(t.remove({2, -3}).has_value() && !t.remove({2, -3}).has_value());
    GIANT_CHECK(t.set_samples(32));
}

GIANT_TEST("terrain: the surface is the mesh's, and continues into neighbours") {
    Terrain t;
    t.set_samples(8); // 8 m apart
    const CellCoord a{0, 0};
    const CellCoord b{1, 0};
    t.set(a, slope(t, a, 10.0f, 0.5f, 0.25f));
    // A plane: the surface is the same plane everywhere on the tile, also
    // between its last sample and the first of the neighbour...
    t.set(b, slope(t, b, 10.0f, 0.5f, 0.25f));
    for (const double x : {0.0, 3.0, 8.0, 59.9, 60.0, 63.99, 64.0, 100.0}) {
        for (const double z : {0.0, 7.0, 33.3, 55.9}) { // past 56 m: row 7 and the missing (0, 1)
            const auto h = t.height_at(x, z);
            GIANT_CHECK(h.has_value());
            GIANT_CHECK(std::fabs(*h - (10.0 + 0.5 * x / 8.0 + 0.25 * z / 8.0)) < 1e-4);
        }
    }
    GIANT_CHECK(!t.height_at(-0.5, 10.0).has_value()); // cell (-1, 0): no tile
    GIANT_CHECK(!t.height_at(10.0, 64.5).has_value()); // cell (0, 1)
    // On the far edge with no neighbour there: the tile's edge, as drawn.
    GIANT_CHECK(std::fabs(*t.height_at(10.0, 64.0) - *t.height_at(10.0, 63.0)) < 1e-6);

    // ...and without the neighbour, the tile's own edge stands in for it.
    t.remove(b);
    const double edge = *t.height_at(56.0, 0.0); // the last sample of row 0
    GIANT_CHECK(std::fabs(*t.height_at(63.0, 0.0) - edge) < 1e-6);

    // Inside a square, the two triangles split on the (0, 0)-(1, 1) diagonal.
    Terrain one;
    one.set_samples(8);
    Terrain::Heights h(64, 0.0f);
    h[1 * 8 + 1] = 8.0f; // sample (1, 1)
    one.set(a, h);
    GIANT_CHECK(std::fabs(*one.height_at(4.0, 4.0) - 4.0) < 1e-6); // on the diagonal: half way
    GIANT_CHECK(std::fabs(*one.height_at(6.0, 2.0) - 2.0) < 1e-6); // triangle (0,0) (1,0) (1,1)
    GIANT_CHECK(std::fabs(*one.height_at(2.0, 6.0) - 2.0) < 1e-6); // triangle (0,0) (0,1) (1,1)
    GIANT_CHECK(std::fabs(*one.height_at(8.0, 8.0) - 8.0) < 1e-6);
    GIANT_CHECK(std::fabs(*one.height_at(-0.0, 0.0) - 0.0) < 1e-6);

    // Sample lookups by world sample number, across tiles and far out.
    GIANT_CHECK(one.sample(1, 1) == 8.0f);
    GIANT_CHECK(one.sample(8, 1) == 0.0f && one.sample(8, 2) == 0.0f); // cell (1, 0) missing: (7, j)
    GIANT_CHECK(one.sample(8, 8) == 0.0f);         // (7, 7), past both edges
    GIANT_CHECK(!one.sample(9, 1).has_value());    // two samples into a missing cell
    GIANT_CHECK(!one.sample(-1, 1).has_value());   // before the tile: nothing to repeat
    GIANT_CHECK(!one.sample(-8LL * 1000000000LL, 1).has_value()); // past what i32 cells hold
    // A tile touching only at a corner does not pull the other's corner to it.
    Terrain corner;
    corner.set_samples(8);
    corner.set({0, 0}, Terrain::Heights(64, 0.0f));
    corner.set({1, 1}, Terrain::Heights(64, 100.0f));
    const CellCoord home{0, 0};
    GIANT_CHECK(corner.sample(8, 8) == 100.0f && corner.sample(8, 8, &home) == 0.0f);
    GIANT_CHECK(std::fabs(*corner.height_at(63.9, 63.9)) < 1e-6);
    GIANT_CHECK(std::fabs(*corner.height_at(64.0, 64.0) - 100.0) < 1e-6); // tile (1, 1)'s own corner
    corner.set({1, 0}, Terrain::Heights(64, 50.0f)); // now they share edges through (1, 0)
    GIANT_CHECK(corner.sample(8, 8, &home) == 100.0f);
    // The same point seen from either side of a corner, whichever tiles are there.
    one.set({1, 0}, Terrain::Heights(64, 3.0f));
    GIANT_CHECK(one.sample(8, 8) == 3.0f); // (1, 1) missing; (8, 7) is in (1, 0)
}

GIANT_TEST("terrain paint: taken away with no copy, as an erase tells those who follow") {
    world::Terrain t;
    t.set_samples(8);
    t.set({0, 0}, world::Terrain::Heights(64, 0.0f));
    world::Terrain::Paint p(64 * world::k_paint_channels, 0);
    p[3] = 77;
    GIANT_CHECK(t.set_paint({0, 0}, p));
    (void)t.take_paint_changes();
    const u8* bytes = t.paint({0, 0})->data();
    const world::Terrain::Paint out = t.take_paint({0, 0});
    GIANT_CHECK(out == p && out.data() == bytes); // the same block, moved
    GIANT_CHECK(t.paint({0, 0}) == nullptr && t.paint_version({0, 0}) == 0);
    const world::TerrainChanges c = t.take_paint_changes();
    GIANT_CHECK(!c.all && c.tiles.size() == 1 && c.tiles[0] == (world::CellCoord{0, 0}));
    GIANT_CHECK(t.take_paint({0, 0}).empty() && t.take_paint({5, 5}).empty());
    GIANT_CHECK(t.take_paint_changes().tiles.empty()); // none there: nothing changed
}

GIANT_TEST("height map: a RAW map read where its bytes lie gives the heights of the one read whole, to the bit") {
    const u32 side = 37;
    std::vector<u8> bytes(usize{side} * side * 2);
    u32 seed = 12345;
    for (u8& b : bytes) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<u8>(seed >> 24);
    }
    world::HeightMap whole;
    GIANT_CHECK(!world::read_height_map(bytes, ".r16", whole));
    world::RawHeightMap raw;
    GIANT_CHECK(!world::raw_height_map(bytes, raw) && raw.side == side);
    bool same = true;
    for (int j = -3; j <= 103; ++j) {
        for (int i = -3; i <= 103; ++i) {
            const double u = i / 100.0 + 0.00137, v = j / 100.0 - 0.00071;
            same = same && std::bit_cast<u32>(raw.at(u, v)) == std::bit_cast<u32>(whole.at(u, v));
        }
    }
    GIANT_CHECK(same);
    GIANT_CHECK(raw.at(0.0, 0.0) == static_cast<float>(bytes[0] | (bytes[1] << 8)) / 65535.0f);
    // Refused as the whole read refuses: odd bytes, not square, a single sample.
    world::RawHeightMap bad;
    GIANT_CHECK(world::raw_height_map(std::span<const u8>(bytes).first(7), bad).has_value());
    GIANT_CHECK(world::raw_height_map(std::span<const u8>(bytes).first(12), bad).has_value());
    GIANT_CHECK(world::raw_height_map(std::span<const u8>(bytes).first(2), bad).has_value());
    GIANT_CHECK(world::raw_height_map({}, bad).has_value() && bad.side == 0);
}

GIANT_TEST("terrain: changes are tracked, a copy is a new terrain") {
    Terrain t;
    t.set_samples(8);
    GIANT_CHECK(t.take_changes().all); // new
    GIANT_CHECK(t.take_changes().tiles.empty() && !t.take_changes().all);
    t.set({1, 1}, Terrain::Heights(64, 0.0f));
    t.modify({1, 1})->at(3) = 2.0f;
    GIANT_CHECK(t.modify({5, 5}) == nullptr);
    t.remove({1, 1});
    t.remove({7, 7}); // no tile: no change
    const TerrainChanges c = t.take_changes();
    GIANT_CHECK(!c.all && c.tiles.size() == 3 && c.tiles[0] == (CellCoord{1, 1}));

    t.set({0, 0}, Terrain::Heights(64, 1.0f));
    Terrain copy = t;
    GIANT_CHECK(copy.identity() != t.identity() && copy.take_changes().all && copy.size() == 1);
    Terrain moved = std::move(copy);
    GIANT_CHECK(moved.size() == 1 && copy.empty() && moved.take_changes().all);

    // A scene copy carries its terrain (and so a new one).
    Scene s;
    s.terrain.set_samples(8);
    s.terrain.set({0, 0}, Terrain::Heights(64, 3.0f));
    const Scene sc = s;
    GIANT_CHECK(sc.terrain.size() == 1 && sc.terrain.identity() != s.terrain.identity());
}

GIANT_TEST("terrain: each tile has a version, new on every change, kept by copies and restores") {
    Terrain t;
    t.set_samples(8);
    GIANT_CHECK(t.version({0, 0}) == 0);
    t.set({0, 0}, Terrain::Heights(64, 1.0f));
    const u64 v1 = t.version({0, 0});
    GIANT_CHECK(v1 != 0);
    t.modify({0, 0})->at(3) = 2.0f;
    const u64 v2 = t.version({0, 0});
    GIANT_CHECK(v2 != v1);
    Terrain copy = t;
    GIANT_CHECK(copy.version({0, 0}) == v2 && copy.identity() != t.identity());
    t.set({0, 0}, Terrain::Heights(64, 1.0f)); // same heights as v1, but set again: new
    GIANT_CHECK(t.version({0, 0}) != v1 && t.version({0, 0}) != v2);
    t.restore({0, 0}, Terrain::Heights(64, 1.0f), v1);
    GIANT_CHECK(t.version({0, 0}) == v1);
    Terrain other;
    other.set_samples(8);
    other.set({5, 5}, Terrain::Heights(64, 0.0f));
    GIANT_CHECK(other.version({5, 5}) != v1 && other.version({5, 5}) != v2); // unique across terrains
    GIANT_CHECK(t.remove({0, 0}) && t.version({0, 0}) == 0);
    Terrain moved = std::move(copy);
    GIANT_CHECK(moved.version({0, 0}) == v2 && copy.version({0, 0}) == 0);
}

GIANT_TEST("terrain: saved with the scene as rows of text, exactly") {
    Scene s;
    s.terrain.set_samples(8);
    s.terrain.material.base_color = {0.1f, 0.2f, 0.3f};
    s.terrain.material.roughness = 0.5f;
    Terrain::Heights h(64);
    for (usize i = 0; i < h.size(); ++i) h[i] = 0.1f * static_cast<float>(i) - 3.3f; // not short in binary
    h[5] = -10000.0f;
    h[6] = 1e-7f;
    s.terrain.set({-1, 2}, h);
    s.terrain.set({0, 0}, Terrain::Heights(64, 0.0f));
    const std::string text = save_scene(s);
    GIANT_CHECK(contains(text, "\"terrain\"") && contains(text, "\"samples\": 8"));
    // Tiles go by z then x: (0, 0) before (-1, 2).
    GIANT_CHECK(text.find("\"0 0 0 0 0 0 0 0\"") < text.find("-10000"));

    Scene back;
    GIANT_CHECK(!load_scene(text, back).has_value());
    GIANT_CHECK(back.terrain.samples() == 8 && back.terrain.size() == 2);
    GIANT_CHECK(*back.terrain.find({-1, 2}) == h); // bit for bit
    GIANT_CHECK(back.terrain.material == s.terrain.material);
    GIANT_CHECK(save_scene(back) == text);

    // No terrain, default look: no key at all.
    GIANT_CHECK(!contains(save_scene(Scene{}), "terrain"));
}

GIANT_TEST("terrain: layers save and load with their images, bands and tiling; bad ones are refused") {
    Scene s;
    TerrainLayer grass;
    grass.base_color = {1.0f, 1.0f, 1.0f};
    grass.maps.base_color = "ground/grass.png";
    grass.maps.normal = "ground/grass_n.png";
    grass.maps.normal_green_down = true;
    grass.tiling = 2.5f;
    grass.far_tiling = 3.0f;
    TerrainLayer rock;
    rock.min_slope = 35.0f;
    rock.slope_blend = 8.0f;
    rock.maps.roughness_metal = "ground/rock_rm.png";
    rock.mud = 0.4f; // (the others: automatic, not written)
    TerrainLayer snow;
    snow.min_height = 1500.0f;
    snow.max_height = 20000.0f;
    snow.height_blend = 60.0f;
    snow.roughness = 0.4f;
    snow.ground = GroundKind::snow;
    s.terrain.material.layers = {grass, rock, snow};
    const std::string text = save_scene(s);
    GIANT_CHECK(contains(text, "\"layers\"") && contains(text, "ground/grass.png"));
    GIANT_CHECK(text.find("\"mud\"") != std::string::npos && text.find("\"mud\"") == text.rfind("\"mud\""));
    Scene back;
    GIANT_CHECK(!load_scene(text, back).has_value());
    GIANT_CHECK(back.terrain.material == s.terrain.material);
    GIANT_CHECK(save_scene(back) == text);
    // A world's terrain settings carry them too.
    WorldIndex world;
    world.cells = {{0, 0}};
    world.terrain_material = s.terrain.material;
    WorldIndex world_back;
    GIANT_CHECK(!load_world_index(save_world_index(world), world_back).has_value());
    GIANT_CHECK(world_back.terrain_material == s.terrain.material);

    const auto refused = [](const std::string& layers, const char* why) {
        return contains(load_error(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8,
            "material": {"base_color": [0.2, 0.2, 0.2], "roughness": 0.9, "layers": )" + layers + "}}}"),
                        why);
    };
    GIANT_CHECK(refused(R"([{"max_slope": 95}])", "max_slope"));
    GIANT_CHECK(refused(R"([{"tiling": 0}])", "tiling"));
    GIANT_CHECK(refused(R"([{"mud": 1.5}])", "mud"));
    GIANT_CHECK(refused(R"([{"far_tiling": 0.5}])", "far_tiling"));
    GIANT_CHECK(refused(R"([{"far_tiling": 17}])", "far_tiling"));
    GIANT_CHECK(refused(R"([{"ground": "lava"}])", "ground"));
    GIANT_CHECK(contains(text, "\"ground\": \"snow\"") && back.terrain.material.layers[2].ground == GroundKind::snow &&
                back.terrain.material.layers[0].ground == GroundKind::automatic);
    GIANT_CHECK(back.terrain.material.layers[0].far_tiling == 3.0f && back.terrain.material.layers[1].far_tiling == 5.0f);
    // A file from before far tiling: 5 times.
    Scene old;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8,
        "material": {"base_color": [0.2, 0.2, 0.2], "roughness": 0.9, "layers": [{"tiling": 2}]}}})", old).has_value());
    GIANT_CHECK(old.terrain.material.layers.size() == 1 && old.terrain.material.layers[0].far_tiling == 5.0f);
    GIANT_CHECK(refused(R"([{"colour": [1, 1, 1]}])", "colour"));
    GIANT_CHECK(refused(R"({"a": 1})", "at most 8"));
    GIANT_CHECK(refused("[{}, {}, {}, {}, {}, {}, {}, {}, {}]", "at most 8"));
    GIANT_CHECK(refused(R"([{"maps": {"base_color": 3}}])", "base_color"));
    // The ground is not metal and has no holes; a scan's own roughness and occlusion images are taken.
    GIANT_CHECK(refused(R"([{"maps": {"metallic": "m.png"}}])", "metallic"));
    GIANT_CHECK(refused(R"([{"maps": {"opacity": "o.png"}}])", "opacity"));
    Scene scans;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8,
        "material": {"base_color": [0.2, 0.2, 0.2], "roughness": 0.9,
                     "layers": [{"maps": {"roughness": "dirt_Roughness.jpg", "occlusion": "dirt_AO.jpg"}}]}}})", scans).has_value());
    GIANT_CHECK(scans.terrain.material.layers.size() == 1 && scans.terrain.material.layers[0].maps.roughness == "dirt_Roughness.jpg" &&
                scans.terrain.material.layers[0].maps.occlusion == "dirt_AO.jpg");
    Scene scans_back;
    GIANT_CHECK(!load_scene(save_scene(scans), scans_back).has_value() && scans_back.terrain.material == scans.terrain.material);
}

GIANT_TEST("terrain: loading is strict") {
    const std::string good = rows_of("0 1 2 3 4 5 6 7");
    GIANT_CHECK(load_error(with_rows(good)).empty());
    GIANT_CHECK(load_error(with_rows(good, R"( "material": {"base_color": [0.1, 0.1, 0.1], "roughness": 1},)")).empty());
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6"))), "must hold 8 heights"));
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6 7 8"))), "must hold 8 heights"));
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6 7", 7))), "must be 8 rows"));
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6 x"))), "terrain.tiles[0].heights[0]"));
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6 7,"))), "one space apart"));
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6 10001"))), "-10000 to 10000"));
    GIANT_CHECK(load_error(with_rows(rows_of("0 1 2 3 4 5 6 nan"))).empty()); // a hole (Terrain, "Holes")
    GIANT_CHECK(contains(load_error(with_rows(rows_of("0 1 2 3 4 5 6 inf"))), "-10000 to 10000"));
    GIANT_CHECK(contains(load_error(with_rows("[1, 2, 3, 4, 5, 6, 7, 8]")), "string of numbers"));
    GIANT_CHECK(contains(load_error(with_rows(good, R"( "colour": 1,)")), "terrain.colour is not a known key"));
    GIANT_CHECK(contains(load_error(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 48}})"),
                         "must be 8, 16, 32, 64 or 128"));
    GIANT_CHECK(contains(load_error(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8, "tiles": [)"
                                    R"({"cell": [0, 0], "heights": )" + good + R"(}, {"cell": [0, 0], "heights": )" +
                                    good + "}]}}"),
                         "is listed twice"));
    GIANT_CHECK(contains(load_error(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8, "tiles": [)"
                                    R"({"cell": [0.5, 0], "heights": )" + good + "}]}}"),
                         "terrain.tiles[0].cell must be [x, z]"));
    // Extra spaces are fine (hand edits).
    GIANT_CHECK(load_error(with_rows(rows_of("  0  1 2 3 4 5 6   7 "))).empty());
}

GIANT_TEST("terrain: hills are smooth, bounded and the same every time") {
    HillsSettings h;
    h.base = 100.0f;
    h.amplitude = 30.0f;
    h.size = 200.0f;
    h.seed = 7;
    float lo = 1e9f, hi = -1e9f;
    float last = hills_height(h, 0.0, 0.0);
    float steepest = 0.0f;
    for (int i = 1; i < 4000; ++i) {
        const float v = hills_height(h, i * 1.0, i * 0.37);
        lo = std::min(lo, v);
        hi = std::max(hi, v);
        steepest = std::max(steepest, std::fabs(v - last));
        last = v;
    }
    GIANT_CHECK(lo >= 70.0f && hi <= 130.0f && hi - lo > 15.0f); // within base +- amplitude, and hilly
    GIANT_CHECK(steepest < 3.0f);                                 // no cliffs between metres
    GIANT_CHECK(hills_height(h, 1234.5, -987.25) == hills_height(h, 1234.5, -987.25));
    HillsSettings other = h;
    other.seed = 8;
    GIANT_CHECK(hills_height(h, 500.0, 500.0) != hills_height(other, 500.0, 500.0));
}

// --- Far ground ---------------------------------------------------------------

#include "giant/world/far_ground.h"

#include <limits>

GIANT_TEST("far ground: chunk sizes, and the chunk of a cell, below zero too") {
    GIANT_CHECK(far_tile_size(0) == 64.0 && far_tile_size(1) == 512.0 && far_tile_size(2) == 4096.0);
    GIANT_CHECK(far_spacing(1) == 16.0 && far_spacing(2) == 128.0);
    GIANT_CHECK((far_chunk_of_cell({7, 8}, 1) == CellCoord{0, 1}));
    GIANT_CHECK((far_chunk_of_cell({-1, -8}, 1) == CellCoord{-1, -1}));
    GIANT_CHECK((far_chunk_of_cell({-9, 63}, 1) == CellCoord{-2, 7}));
    GIANT_CHECK((far_chunk_of_cell({-1, 64}, 2) == CellCoord{-1, 1}));
    GIANT_CHECK((far_parent({-1, 8}) == CellCoord{-1, 1}));
    GIANT_CHECK(far_chunk_file_name({-3, 12}) == "-3_12.ground.json");
}

GIANT_TEST("far ground: a chunk takes the finer tile's heights at its own sample points") {
    const usize n = k_far_samples;
    Terrain::Heights chunk(n * n, 7.0f);
    Terrain::Heights tile(16 * 16);
    for (usize k = 0; k < tile.size(); ++k) tile[k] = static_cast<float>(k);
    // Cell (9, -6) is (1, 2) in chunk (1, -1): its 4 x 4 block starts at sample (4, 8).
    far_fill(1, {1, -1}, {9, -6}, &tile, 16, chunk);
    for (usize b = 0; b < 4; ++b) {
        for (usize a = 0; a < 4; ++a) {
            GIANT_CHECK(chunk[(8 + b) * n + 4 + a] == tile[b * 4 * 16 + a * 4]); // every 4th: 16 m apart
        }
    }
    GIANT_CHECK(chunk[0] == 7.0f && chunk[8 * n + 3] == 7.0f && chunk[12 * n + 4] == 7.0f); // the rest untouched
    far_fill(1, {1, -1}, {9, -6}, nullptr, 32, chunk);
    GIANT_CHECK(std::isnan(chunk[8 * n + 4]) && std::isnan(chunk[11 * n + 7]) && chunk[8 * n + 8] == 7.0f);
    // Level 2 from a level-1 chunk: every 8th of its samples (128 m).
    Terrain::Heights l1(n * n);
    for (usize k = 0; k < l1.size(); ++k) l1[k] = static_cast<float>(k) * 0.5f;
    Terrain::Heights l2(n * n, 0.0f);
    far_fill(2, {0, 0}, {7, 7}, &l1, k_far_samples, l2);
    GIANT_CHECK(l2[28 * n + 28] == l1[0] && l2[31 * n + 29] == l1[24 * n + 8]);
}

GIANT_TEST("far ground: chunks as text, exact, with holes, read strictly") {
    const usize n = k_far_samples;
    Terrain::Heights h(n * n);
    for (usize k = 0; k < h.size(); ++k) h[k] = 0.1f * static_cast<float>(k) - 37.3f;
    h[5] = std::numeric_limits<float>::quiet_NaN();
    h[n * n - 1] = -k_max_terrain_height;
    const std::string text = save_far_chunk(2, {-4, 9}, h);
    GIANT_CHECK(contains(text, "\"giant-ground\"") && contains(text, " - "));
    Terrain::Heights back;
    GIANT_CHECK(!load_far_chunk(text, 2, {-4, 9}, back).has_value());
    GIANT_CHECK(back.size() == h.size() && std::isnan(back[5]));
    bool same = true;
    for (usize k = 0; k < h.size(); ++k) same = same && (k == 5 || back[k] == h[k]); // bit for bit
    GIANT_CHECK(same);

    Terrain::Heights untouched{1.0f};
    const auto wrong_level = load_far_chunk(text, 1, {-4, 9}, untouched);
    GIANT_CHECK(wrong_level.has_value() && contains(wrong_level->message, "level"));
    const auto wrong_chunk = load_far_chunk(text, 2, {-4, 8}, untouched);
    GIANT_CHECK(wrong_chunk.has_value() && contains(wrong_chunk->message, "chunk"));
    std::string short_row = text;
    short_row.replace(short_row.find(" - "), 3, " ");
    GIANT_CHECK(load_far_chunk(short_row, 2, {-4, 9}, untouched).has_value());
    std::string too_high = text;
    too_high.replace(too_high.find(" - "), 3, " 10001 ");
    GIANT_CHECK(load_far_chunk(too_high, 2, {-4, 9}, untouched).has_value());
    std::string junk = text;
    junk.replace(junk.find(" - "), 3, " -x ");
    GIANT_CHECK(load_far_chunk(junk, 2, {-4, 9}, untouched).has_value());
    GIANT_CHECK(untouched.size() == 1 && untouched[0] == 1.0f); // left alone on failure
}

GIANT_TEST("terrain: bigger tiles, with holes, for the far ground") {
    Terrain t(512.0, true);
    GIANT_CHECK(t.set_samples(32) && t.tile_size() == 512.0 && t.spacing() == 16.0);
    GIANT_CHECK((t.tile_of(-1.0, 1023.0) == CellCoord{-1, 1}));
    Terrain::Heights h(32 * 32, 5.0f);
    h[0] = std::numeric_limits<float>::quiet_NaN();
    t.set({1, 0}, h);
    GIANT_CHECK(t.height_at(512.0 + 40.0, 40.0).value() == 5.0);
    GIANT_CHECK(!t.height_at(-10.0, 40.0).has_value());
    const Terrain copy = t;
    GIANT_CHECK(copy.tile_size() == 512.0 && copy.find({1, 0}) != nullptr);
}

// --- Brushes and height maps ------------------------------------------------------

#include "giant/world/height_map.h"
#include "giant/world/terrain_brush.h"

GIANT_TEST("terrain brush: full inside, easing to nothing at the rim") {
    Brush b;
    b.radius = 10.0;
    b.falloff = 0.5f;
    GIANT_CHECK(brush_weight(b, 0.0) == 1.0f && brush_weight(b, 5.0) == 1.0f);
    GIANT_CHECK(brush_weight(b, 7.5) == 0.5f && brush_weight(b, 10.0) == 0.0f && brush_weight(b, 11.0) == 0.0f);
    GIANT_CHECK(brush_weight(b, 6.0) > brush_weight(b, 9.0));
    b.falloff = 0.0f;
    GIANT_CHECK(brush_weight(b, 9.99) == 1.0f);
}

GIANT_TEST("terrain brush: raise, lower and flatten change only what the brush reaches, across tiles") {
    Terrain t;
    t.set_samples(16); // 4 m apart
    t.set({0, 0}, Terrain::Heights(256, 1.0f));
    t.set({1, 0}, Terrain::Heights(256, 1.0f));
    Brush b;
    b.radius = 10.0;
    b.strength = 2.0f;
    b.falloff = 0.0f;
    std::vector<CellCoord> changed;
    apply_brush(t, b, 64.0, 8.0, changed); // on the border of the two tiles
    GIANT_CHECK(changed.size() == 2);
    GIANT_CHECK(t.height_at(64.0, 8.0).value() == 3.0 && t.height_at(56.0, 8.0).value() == 3.0);
    GIANT_CHECK(t.height_at(76.0, 8.0).value() == 1.0); // 12 m away: out of reach
    GIANT_CHECK(t.find({0, 0})->at(0) == 1.0f);
    b.op = BrushOp::lower;
    b.strength = 0.5f;
    changed.clear();
    apply_brush(t, b, 64.0, 8.0, changed);
    GIANT_CHECK(t.height_at(64.0, 8.0).value() == 2.5);
    b.op = BrushOp::flatten;
    b.strength = 1.0f;
    b.height = -4.0f;
    apply_brush(t, b, 64.0, 8.0, changed);
    GIANT_CHECK(t.height_at(64.0, 8.0).value() == -4.0 && t.height_at(76.0, 8.0).value() == 1.0);
    // No tile, no change; never past the height limit.
    changed.clear();
    apply_brush(t, b, 500.0, 500.0, changed);
    GIANT_CHECK(changed.empty());
    b.op = BrushOp::raise;
    b.strength = 1e6f;
    apply_brush(t, b, 20.0, 20.0, changed);
    GIANT_CHECK(t.height_at(20.0, 20.0).value() == k_max_terrain_height);
}

GIANT_TEST("terrain brush: smooth evens out a spike, using its neighbours across a tile edge") {
    Terrain t;
    t.set_samples(16);
    t.set({0, 0}, Terrain::Heights(256, 0.0f));
    t.set({1, 0}, Terrain::Heights(256, 0.0f));
    (*t.modify({1, 0}))[0] = 9.0f; // sample (16, 0): on the tile edge
    Brush b;
    b.op = BrushOp::smooth;
    b.radius = 2.0;
    b.strength = 1.0f;
    b.falloff = 0.0f;
    std::vector<CellCoord> changed;
    apply_brush(t, b, 64.0, 0.0, changed); // reaches only that sample (4 m spacing)
    // Its 3 x 3 has 6 samples (row -1 has none): 9 / 6.
    GIANT_CHECK(std::fabs(t.find({1, 0})->at(0) - 1.5f) < 1e-5f);
    GIANT_CHECK(t.find({0, 0})->at(15) == 0.0f); // the neighbours themselves untouched (outside the radius)
}

GIANT_TEST("terrain brush: a stroke has a dab at least every quarter radius") {
    Brush b;
    b.radius = 4.0;
    const GroundPoint points[] = {{0.0, 0.0}, {10.0, 0.0}, {10.0, 0.0}};
    const std::vector<GroundPoint> dabs = brush_dabs(b, points);
    GIANT_CHECK(dabs.size() == 1 + 10 + 1);
    for (usize k = 1; k < dabs.size(); ++k) {
        GIANT_CHECK(std::hypot(dabs[k].x - dabs[k - 1].x, dabs[k].z - dabs[k - 1].z) <= 1.0 + 1e-9);
    }
    GIANT_CHECK(dabs.back().x == 10.0);
    // Over a limit, the stroke is cut short past it (refused by the caller).
    GIANT_CHECK(brush_dabs(b, points, 5).size() == 6);
    GIANT_CHECK(brush_dabs(b, points, 12).size() == 12);
}

GIANT_TEST("terrain brush: a dab that changes no height leaves its tiles as they were") {
    Terrain t;
    t.set_samples(16);
    t.set({0, 0}, Terrain::Heights(256, 2.0f));
    const u64 version = t.version({0, 0});
    std::vector<CellCoord> changed;
    Brush b;
    b.strength = 0.0f; // raise by nothing
    apply_brush(t, b, 30.0, 30.0, changed);
    b.op = BrushOp::smooth; // flat already
    b.strength = 1.0f;
    apply_brush(t, b, 30.0, 30.0, changed);
    b.op = BrushOp::flatten;
    b.height = 2.0f;
    apply_brush(t, b, 30.0, 30.0, changed);
    GIANT_CHECK(changed.empty() && t.version({0, 0}) == version);
    b.height = 3.0f;
    apply_brush(t, b, 30.0, 30.0, changed);
    GIANT_CHECK(changed.size() == 1 && t.version({0, 0}) != version);
}

GIANT_TEST("terrain brush: a large smooth reads only the tiles there are") {
    Terrain t;
    t.set_samples(16);
    Terrain::Heights spike(256, 0.0f);
    spike[8 * 16 + 8] = 9.0f;
    t.set({0, 0}, spike);
    Brush b;
    b.op = BrushOp::smooth;
    b.radius = 1500.0; // over 2 million samples of square, one tile of ground
    b.falloff = 0.0f;
    std::vector<CellCoord> changed;
    const auto start = std::chrono::steady_clock::now();
    apply_brush(t, b, 32.0, 32.0, changed);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    GIANT_CHECK(changed.size() == 1 && t.find({0, 0})->at(8 * 16 + 8) == 1.0f);
    GIANT_CHECK(seconds < 1.0); // was ~3.6 s (debug) reading every sample of the square
}

GIANT_TEST("height maps: 16-bit RAW and PGM read as 0 to 1, bilinear between samples") {
    std::vector<u8> raw = {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F, 0x00, 0x80}; // 2 x 2: 0, 1, ~0.5, ~0.5
    HeightMap m;
    GIANT_CHECK(!read_height_map(raw, ".R16", m).has_value());
    GIANT_CHECK(m.width == 2 && m.height == 2 && m.values[0] == 0.0f && m.values[1] == 1.0f);
    GIANT_CHECK(std::fabs(m.at(0.5, 0.0) - 0.5f) < 1e-6f && m.at(-1.0, 2.0) == m.values[2]);
    const std::string p2 = "P2\n# made by hand\n3 2\n10\n0 5 10\n10 5 0\n";
    GIANT_CHECK(!read_height_map({reinterpret_cast<const u8*>(p2.data()), p2.size()}, ".pgm", m).has_value());
    GIANT_CHECK(m.width == 3 && m.height == 2 && m.values[1] == 0.5f && m.values[3] == 1.0f);
    std::string p5 = "P5 2 2 65535\n";
    for (const int b : {0x00, 0x00, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x01}) p5.push_back(static_cast<char>(b));
    GIANT_CHECK(!read_height_map({reinterpret_cast<const u8*>(p5.data()), p5.size()}, ".pgm", m).has_value());
    GIANT_CHECK(m.values[1] == 1.0f && m.values[3] == 1.0f / 65535.0f);

    HeightMap untouched;
    std::vector<u8> odd(6, 0);
    GIANT_CHECK(read_height_map(odd, ".raw", untouched).has_value()); // 3 samples: not square
    const std::string short_p5 = "P5 4 4 255\n\x01\x02";
    GIANT_CHECK(read_height_map({reinterpret_cast<const u8*>(short_p5.data()), short_p5.size()}, ".pgm", untouched)
                    .has_value());
    const std::string big = "P2 2 1 10\n0 11\n";
    GIANT_CHECK(read_height_map({reinterpret_cast<const u8*>(big.data()), big.size()}, ".pgm", untouched).has_value());
    GIANT_CHECK(read_height_map(raw, ".png", untouched).has_value());
    // Numbers are separated, and at most 10 digits.
    for (const std::string bad : {"P22 1 10\n0 1\n", "P2 2 1 10\n0000000000005 1\n", "P2 2 1 10\n0 1x\n",
                                  "P2 2 1 10\n01\n"}) {
        GIANT_CHECK(read_height_map({reinterpret_cast<const u8*>(bad.data()), bad.size()}, ".pgm", untouched)
                        .has_value());
    }
    GIANT_CHECK(untouched.width == 0);
}

GIANT_TEST("terrain dent: a crater's bowl with a rim, a footprint stretched along its yaw, across tiles") {
    Dent d;
    d.radius = 8.0;
    d.depth = 2.0f;
    d.rim = 0.25f;
    GIANT_CHECK(dent_offset(d, 0.0, 0.0) == -2.0f);
    GIANT_CHECK(dent_offset(d, 8.0, 0.0) == 0.0f);                        // the bowl's edge
    GIANT_CHECK(std::fabs(dent_offset(d, 10.0, 0.0) - 0.5f) < 1e-5f);      // the rim's top (1.25 radius)
    GIANT_CHECK(dent_offset(d, 12.0, 0.0) == 0.0f && dent_offset(d, 30.0, 0.0) == 0.0f);
    GIANT_CHECK(dent_reach(d) == 12.0);
    Terrain t;
    t.set_samples(32); // 2 m apart
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    t.set({1, 0}, Terrain::Heights(1024, 5.0f));
    std::vector<CellCoord> changed;
    apply_dent(t, d, 64.0, 32.0, changed); // on the border of the two tiles
    GIANT_CHECK(changed.size() == 2);
    GIANT_CHECK(std::fabs(t.height_at(64.0, 32.0).value() - 3.0) < 1e-5);
    GIANT_CHECK(std::fabs(t.height_at(54.0, 32.0).value() - 5.5) < 1e-5); // the rim, 10 m west
    GIANT_CHECK(t.height_at(64.0, 50.0).value() == 5.0);                  // 18 m away: untouched
    // A footprint 3 m long (half 1.5) and 1 m wide (half 0.5), its length along +z.
    Dent foot;
    foot.radius = 2.0;
    foot.depth = 1.0f;
    foot.rim = 0.0f;
    foot.stretch = 3.0f;
    foot.yaw = 0.5f * 3.14159265f;
    changed.clear();
    apply_dent(t, foot, 20.0, 20.0, changed);
    GIANT_CHECK(changed.size() == 1 && changed[0] == (CellCoord{0, 0}));
    GIANT_CHECK(t.height_at(20.0, 24.0).value() < 5.0);  // along its length: pressed in
    GIANT_CHECK(t.height_at(24.0, 20.0).value() == 5.0); // as far across: not
    // Bad numbers change nothing.
    changed.clear();
    Dent bad = d;
    bad.depth = NAN;
    apply_dent(t, bad, 64.0, 32.0, changed);
    apply_dent(t, d, INFINITY, 32.0, changed);
    GIANT_CHECK(changed.empty());
}

#include "giant/world/ground_damage.h"

GIANT_TEST("ground damage: dents follow in the terrain; restore puts every tile back with its version") {
    Terrain t;
    t.set_samples(32);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    t.set({1, 0}, Terrain::Heights(1024, 5.0f));
    t.set({3, 0}, Terrain::Heights(1024, 5.0f));
    const u64 v0 = t.version({0, 0}), v1 = t.version({1, 0}), v3 = t.version({3, 0});
    GroundDamage damage;
    Dent d;
    d.radius = 8.0;
    d.depth = 2.0f;
    std::vector<CellCoord> changed;
    damage.dent(t, d, 64.0, 32.0, changed);
    damage.dent(t, d, 66.0, 32.0, changed); // again, deeper
    damage.dent(t, d, 200.0, 32.0, changed); // tile 3
    GIANT_CHECK(damage.tiles() == 3 && damage.dents() == 3);
    GIANT_CHECK(t.height_at(65.0, 32.0).value() < 2.0);
    // A save: the ground as it was meanwhile, then dented again.
    damage.lift(t);
    GIANT_CHECK(t.version({0, 0}) == v0 && t.version({1, 0}) == v1 && t.height_at(65.0, 32.0).value() == 5.0);
    const u64 dented = t.version({1, 0});
    damage.put_back(t);
    // Put back as exactly as it was: the same version (nothing that follows it sees a change).
    GIANT_CHECK(t.height_at(65.0, 32.0).value() < 2.0 && t.version({1, 0}) != v1);
    GIANT_CHECK(t.version({1, 0}) != dented); // (lifted, it was v1)
    damage.lift(t);
    damage.put_back(t);
    const u64 again = t.version({1, 0});
    damage.lift(t);
    damage.put_back(t);
    GIANT_CHECK(t.version({1, 0}) == again);
    // Tile 3 edited otherwise (a sculpt): kept as that made it.
    Terrain::Heights* h = t.modify({3, 0});
    (*h)[0] = 9.0f;
    GIANT_CHECK(damage.restore(t) == 2);
    GIANT_CHECK(t.version({0, 0}) == v0 && t.version({1, 0}) == v1 && t.version({3, 0}) != v3);
    GIANT_CHECK(t.height_at(65.0, 32.0).value() == 5.0 && t.height_at(200.0, 32.0).value() < 5.0);
    GIANT_CHECK(damage.tiles() == 0 && damage.dents() == 0);
    // Out of every tile: nothing kept, no dent counted. Over a tile's
    // corner of the bounds but not its ground: not kept either.
    damage.dent(t, d, 2000.0, 32.0, changed);
    GIANT_CHECK(damage.tiles() == 0 && damage.dents() == 0);
    Dent small;
    small.radius = 2.0;
    small.depth = 1.0f;
    small.rim = 0.0f;
    damage.dent(t, small, 62.0, 32.0, changed); // within tile 0 (reaches x 59 to 65: tile 1 too by its box)
    GIANT_CHECK(damage.tiles() == 1 && damage.dents() == 1);
    damage.restore(t);
}

GIANT_TEST("ground damage: a dented tile goes away with its cell and comes back dented; stopping and saves leave it be") {
    Terrain t;
    t.set_samples(32);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    t.set({1, 0}, Terrain::Heights(1024, 5.0f));
    const u64 v0 = t.version({0, 0});
    GroundDamage damage;
    Dent d;
    d.radius = 6.0;
    d.depth = 2.0f;
    std::vector<CellCoord> changed;
    damage.dent(t, d, 20.0, 20.0, changed); // tile 0 alone
    GIANT_CHECK(changed.size() == 1 && damage.under(t, {0, 0}) == v0 && !damage.under(t, {1, 0}));
    const Terrain::Heights dented = *t.find({0, 0});
    // Away: the tile as it was (heights and version: its cell matches its file), the dents kept aside.
    GIANT_CHECK(damage.send_away(t, {0, 0}) && !damage.send_away(t, {1, 0}));
    GIANT_CHECK(t.version({0, 0}) == v0 && t.height_at(20.0, 20.0).value() == 5.0);
    GIANT_CHECK(damage.away_tiles() == 1 && damage.away({0, 0}) != nullptr && *damage.away({0, 0}) == dented);
    GIANT_CHECK(!damage.under(t, {0, 0}) && damage.ours_tiles(t).empty());
    t.remove({0, 0}); // (the cell streams out)
    // Saves meanwhile leave it aside; so does a dent elsewhere.
    damage.lift(t);
    damage.put_back(t);
    damage.dent(t, d, 84.0, 20.0, changed); // tile 1
    GIANT_CHECK(damage.away_tiles() == 1 && damage.tiles() == 2);
    // Back from its file (a new version): dented again, as it went.
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    const u64 file = t.version({0, 0});
    GIANT_CHECK(damage.bring_back(t, {0, 0}) && !damage.bring_back(t, {0, 0}));
    GIANT_CHECK(*t.find({0, 0}) == dented && damage.under(t, {0, 0}) == file && damage.away_tiles() == 0);
    // Away again, and stopping: nothing to put back there (its file is as authored), the rest is.
    GIANT_CHECK(damage.send_away(t, {0, 0}));
    t.remove({0, 0});
    GIANT_CHECK(damage.restore(t) == 1 && t.height_at(84.0, 20.0).value() == 5.0 && damage.tiles() == 0);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    GIANT_CHECK(!damage.bring_back(t, {0, 0}) && t.height_at(20.0, 20.0).value() == 5.0);
    // Kept for good (keep_damage): those in are; one out stays a dent, kept aside.
    damage.dent(t, d, 20.0, 20.0, changed);
    damage.dent(t, d, 84.0, 20.0, changed);
    GIANT_CHECK(damage.send_away(t, {1, 0}));
    t.remove({1, 0});
    const std::vector<GroundDamage::Kept> kept = damage.keep(t);
    GIANT_CHECK(kept.size() == 1 && (kept[0].cell == CellCoord{0, 0}) && damage.away_tiles() == 1);
    // Under another layer: under_version follows the tile at the version over ours.
    damage.forget();
    damage.dent(t, d, 20.0, 20.0, changed);
    const u64 ours = t.version({0, 0});
    GIANT_CHECK(damage.under_version(t, {0, 0}, ours).has_value() && !damage.under_version(t, {0, 0}, ours + 1));
    damage.restore(t);
}

GIANT_TEST("ground damage: dents over a game's ground go away and come back in layers, as PhysicsState sends them") {
    Terrain t;
    t.set_samples(32);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    const u64 file = t.version({0, 0});
    GroundDamage game, play; // a loaded game's ground, and this run's dents over it
    GIANT_CHECK(game.press(t, {0, 0}, Terrain::Heights(1024, 4.0f)));
    const u64 game_ours = t.version({0, 0});
    Dent d;
    d.radius = 6.0;
    d.depth = 2.0f;
    std::vector<CellCoord> changed;
    play.dent(t, d, 20.0, 20.0, changed);
    const Terrain::Heights both = *t.find({0, 0});
    // The chain down to the file: the dents' tile was the game's, the game's was the file's.
    GIANT_CHECK(play.under(t, {0, 0}) == game_ours && game.under_version(t, {0, 0}, game_ours) == file);
    GIANT_CHECK(!game.under(t, {0, 0})); // (not at the top)
    // Away: the dents first, then the game's: the file's tile, version and all.
    GIANT_CHECK(play.send_away(t, {0, 0}) && game.send_away(t, {0, 0}));
    GIANT_CHECK(t.version({0, 0}) == file && t.height_at(20.0, 20.0).value() == 5.0);
    t.remove({0, 0});
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    // Back: the game's first, then the dents over it, as they were.
    GIANT_CHECK(game.bring_back(t, {0, 0}) && play.bring_back(t, {0, 0}));
    GIANT_CHECK(*t.find({0, 0}) == both && t.height_at(2.0, 2.0).value() == 4.0);
    // Stopping (the dents) then the game closed: the file's heights.
    play.restore(t);
    GIANT_CHECK(t.height_at(20.0, 20.0).value() == 4.0);
    game.restore(t);
    GIANT_CHECK(t.height_at(20.0, 20.0).value() == 5.0);
    // A tile of another size back: what was kept aside goes (it cannot go back).
    play.dent(t, d, 20.0, 20.0, changed);
    GIANT_CHECK(play.send_away(t, {0, 0}));
    t.remove({0, 0});
    Terrain other;
    other.set_samples(16);
    GIANT_CHECK(!play.bring_back(other, {0, 0}) && play.away_tiles() == 1); // (another terrain: untouched)
    // A dent over an entry kept aside whose tile is in again (not brought back): a fresh dent there.
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    play.dent(t, d, 20.0, 20.0, changed);
    GIANT_CHECK(play.away_tiles() == 0 && play.under(t, {0, 0}).has_value());
    play.restore(t);
}

GIANT_TEST("terrain dent: turned, its length runs from +x toward +z; past the farthest reach, nothing") {
    Terrain t;
    t.set_samples(32);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    Dent foot;
    foot.radius = 2.0;
    foot.depth = 1.0f;
    foot.rim = 0.0f;
    foot.stretch = 4.0f;
    foot.yaw = 0.25f * 3.14159265f; // 45 degrees
    std::vector<CellCoord> changed;
    apply_dent(t, foot, 32.0, 32.0, changed);
    GIANT_CHECK(t.height_at(36.0, 36.0).value() < 5.0);  // along (+x, +z)
    GIANT_CHECK(t.height_at(36.0, 28.0).value() == 5.0); // across it
    Dent huge;
    huge.radius = 1e300;
    GIANT_CHECK(dent_reach(huge) == 0.0);
    huge.radius = INFINITY;
    GIANT_CHECK(dent_offset(huge, 0.0, 0.0) == 0.0f);
    changed.clear();
    huge.radius = 1e300;
    apply_dent(t, huge, 32.0, 32.0, changed);
    GIANT_CHECK(changed.empty());
}

GIANT_TEST("terrain dent: a stamp's own shape, turned with its yaw, nothing past its grid") {
    // An L: a bar 8 m along u (from 0) and 2 m across, and a foot 2 m along at its end reaching 4 m across.
    auto stamp = std::make_shared<DentStamp>();
    stamp->along = 9;
    stamp->across = 5;
    stamp->cell = 1.0;
    stamp->u0 = -4.0;
    stamp->v0 = -2.0;
    stamp->offsets.assign(45, 0.0f);
    for (u32 i = 0; i < 9; ++i) stamp->offsets[2 * 9 + i] = -1.0f; // v 0
    for (u32 j = 0; j < 5; ++j) stamp->offsets[j * 9 + 8] = -1.0f;  // u 4
    GIANT_CHECK(std::fabs(stamp->reach() - std::sqrt(16.0 + 4.0)) < 1e-9);
    Dent dent;
    dent.stamp = stamp;
    GIANT_CHECK(dent_offset(dent, 0.0, 0.0) == -1.0f && dent_offset(dent, 0.0, 2.0) == 0.0f && dent_offset(dent, 4.0, 2.0) == -1.0f);
    GIANT_CHECK(std::fabs(dent_offset(dent, 0.0, 0.5) + 0.5f) < 1e-6f); // linear between samples
    GIANT_CHECK(dent_offset(dent, 6.0, 0.0) == 0.0f && dent_offset(dent, 0.0, -3.5) == 0.0f); // past it
    // Turned a quarter (its length along +z): the foot's reach across at z 36.
    Terrain t;
    t.set_samples(64);
    t.set({0, 0}, Terrain::Heights(4096, 5.0f));
    dent.yaw = 0.5f * 3.14159265f;
    std::vector<CellCoord> changed;
    apply_dent(t, dent, 32.0, 32.0, changed);
    GIANT_CHECK(changed.size() == 1);
    GIANT_CHECK(t.height_at(32.0, 32.0).value() < 4.5 && t.height_at(32.0, 36.0).value() < 4.5);
    GIANT_CHECK(t.height_at(34.0, 32.0).value() == 5.0 && t.height_at(30.0, 36.0).value() < 4.5); // (v is -x once turned)
    GIANT_CHECK(t.height_at(32.0, 40.0).value() == 5.0 && t.height_at(32.0, 24.0).value() == 5.0);
    // A stamp that does not add up: no dent.
    auto bad = std::make_shared<DentStamp>(*stamp);
    bad->offsets.pop_back();
    Dent broken;
    broken.stamp = bad;
    GIANT_CHECK(dent_reach(broken) == 0.0 && dent_offset(broken, 0.0, 0.0) == 0.0f);
    changed.clear();
    apply_dent(t, broken, 32.0, 32.0, changed);
    GIANT_CHECK(changed.empty());
}

GIANT_TEST("ground kinds: set, else from the images' names, else pale grey is snow, else dirt; how each gives, wet and snowed on") {
    TerrainLayer l;
    GIANT_CHECK(ground_kind_of(l) == GroundKind::dirt);
    l.maps.base_color = "Textures/Rocks/Snow_Fresh_4K_BaseColor.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::snow); // (the folder's "Rocks" not read)
    l.maps.base_color = "C:\\Scans\\Muddy_Ground_albedo.jpg";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::mud);
    l.maps.base_color = "beach_sand.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::sand);
    l.maps.base_color = "mossy_cliff.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::rock);
    l.maps.base_color = "forest_floor.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::grass);
    l.maps.base_color = "Red_Sandstone_01.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::rock);
    l.maps.base_color = "clay_brick_wall.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::rock);
    l.maps.base_color = "pebble_beach.png";
    GIANT_CHECK(ground_kind_of(l) == GroundKind::gravel);
    l.maps.base_color = "lattice_slice.png"; // (no word begins with ice)
    GIANT_CHECK(ground_kind_of(l) == GroundKind::dirt);
    // A scan named by its id, tinted white as scans are: dirt, not snow (a tint is not the ground's colour).
    l.maps.base_color = "uk4mbcafw_4K_Albedo.jpg";
    l.base_color = {1.0f, 1.0f, 1.0f};
    GIANT_CHECK(ground_kind_of(l) == GroundKind::dirt);
    l.maps.base_color.clear();
    l.maps.roughness = "Frozen_Lake_Ice_Roughness.png"; // (any of its images)
    GIANT_CHECK(ground_kind_of(l) == GroundKind::snow);
    l.ground = GroundKind::gravel;
    GIANT_CHECK(ground_kind_of(l) == GroundKind::gravel);
    TerrainLayer pale;
    pale.base_color = {0.8f, 0.82f, 0.85f};
    GIANT_CHECK(ground_kind_of(pale) == GroundKind::snow);
    for (const GroundKind k : {GroundKind::automatic, GroundKind::rock, GroundKind::gravel, GroundKind::dirt, GroundKind::grass,
                               GroundKind::sand, GroundKind::mud, GroundKind::snow}) {
        GIANT_CHECK(ground_kind_from_string(to_string(k)) == k);
    }
    GIANT_CHECK(!ground_kind_from_string("lava").has_value());
    // Snow gives most, then mud, sand, dirt, grass, gravel, rock; mud's rim is highest.
    const float order[] = {ground_give(GroundKind::snow).give, ground_give(GroundKind::mud).give, ground_give(GroundKind::sand).give,
                           ground_give(GroundKind::dirt).give, ground_give(GroundKind::grass).give,
                           ground_give(GroundKind::gravel).give, ground_give(GroundKind::rock).give};
    for (usize i = 1; i < std::size(order); ++i) GIANT_CHECK(order[i] < order[i - 1]);
    GIANT_CHECK(ground_give(GroundKind::dirt) == GroundGive{});
    // Wet dirt goes toward mud, wet rock stays rock; snow lies over everything.
    const GroundGive wet = ground_give(ground_give(GroundKind::dirt), 1.0f, 0.0f);
    GIANT_CHECK(wet.give > 1.3f && wet.rim > 0.3f);
    GIANT_CHECK(ground_give(ground_give(GroundKind::rock), 1.0f, 0.0f) == ground_give(GroundKind::rock));
    GIANT_CHECK(ground_give(ground_give(GroundKind::rock), 0.0f, 1.0f) == ground_give(GroundKind::snow));
    GIANT_CHECK(ground_give(GroundGive{}, NAN, NAN) == GroundGive{});
}

GIANT_TEST("ground give: the layers as they show at a point (bands, paint), dirt where there is no ground") {
    Terrain t;
    t.set_samples(64);
    t.set({0, 0}, Terrain::Heights(4096, 5.0f));
    TerrainMaterial m;
    GIANT_CHECK(ground_give_at(t, m, 10.0, 10.0) == GroundGive{});
    TerrainLayer grass;
    grass.ground = GroundKind::grass;
    TerrainLayer snow;
    snow.ground = GroundKind::snow;
    snow.min_height = 100.0f; // above 100 m only
    snow.height_blend = 1.0f;
    snow.min_slope = -10.0f; // (on level ground too: a band's edge at 0 lets half through)
    m.layers = {grass, snow};
    GIANT_CHECK(ground_give_at(t, m, 10.0, 10.0) == ground_give(GroundKind::grass));
    GIANT_CHECK(ground_give_at(t, m, 500.0, 10.0) == GroundGive{}); // (no ground)
    // Painted snow over the grass at the sample nearest.
    world::Terrain::Paint paint(64 * 64 * k_paint_channels, 0);
    paint[(10 * 64 + 10) * k_paint_channels + 0] = 255;
    GIANT_CHECK(t.set_paint({0, 0}, paint));
    GIANT_CHECK(ground_give_at(t, m, 10.0, 10.0) == ground_give(GroundKind::snow));
    GIANT_CHECK(ground_give_at(t, m, 20.0, 20.0) == ground_give(GroundKind::grass));
    // High up, the snow band.
    t.set({0, 0}, Terrain::Heights(4096, 200.0f));
    GIANT_CHECK(ground_give_at(t, m, 20.0, 20.0) == ground_give(GroundKind::snow));
    // The weather's: snow lying over the grass.
    t.set({0, 0}, Terrain::Heights(4096, 5.0f));
    GIANT_CHECK(ground_give_at(t, m, 20.0, 20.0, 0.0f, 1.0f) == ground_give(GroundKind::snow));
}

GIANT_TEST("ground damage: keep leaves the dents as the ground, hands back before and after, and forgets them") {
    Terrain t;
    t.set_samples(32);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    t.set({1, 0}, Terrain::Heights(1024, 5.0f));
    t.set({3, 0}, Terrain::Heights(1024, 5.0f));
    const u64 v1 = t.version({1, 0});
    GroundDamage damage;
    Dent d;
    d.radius = 8.0;
    d.depth = 2.0f;
    std::vector<CellCoord> changed;
    damage.dent(t, d, 64.0, 32.0, changed);  // tiles 0 and 1
    damage.dent(t, d, 200.0, 32.0, changed); // tile 3
    // Tile 3 edited otherwise since: not ours to keep.
    t.modify({3, 0})->at(0) = 6.0f;
    const u64 dented = t.version({1, 0});
    const std::vector<GroundDamage::Kept> kept = damage.keep(t);
    GIANT_CHECK(kept.size() == 2 && kept[0].cell == (CellCoord{0, 0}) && kept[1].cell == (CellCoord{1, 0}));
    GIANT_CHECK(kept[1].before_version == v1 && kept[1].after_version == dented && kept[1].before[0] == 5.0f);
    GIANT_CHECK(kept[1].after == *t.find({1, 0}));
    GIANT_CHECK(damage.tiles() == 0 && damage.dents() == 0);
    // Nothing to put back: the dents stay.
    GIANT_CHECK(damage.restore(t) == 0 && t.height_at(65.0, 32.0).value() < 4.0 && t.version({1, 0}) == dented);
    // An undo of it, and a redo: exactly as each was.
    t.restore({1, 0}, kept[1].before, kept[1].before_version);
    GIANT_CHECK(t.version({1, 0}) == v1 && t.height_at(65.0, 32.0).value() == 5.0);
    t.restore({1, 0}, kept[1].after, kept[1].after_version);
    GIANT_CHECK(t.version({1, 0}) == dented);
}

GIANT_TEST("ground damage: a pressed tile is kept aside as a dent's; dents over it go back to it; both lift exactly") {
    Terrain t;
    t.set_samples(32);
    t.set({0, 0}, Terrain::Heights(1024, 5.0f));
    t.set({1, 0}, Terrain::Heights(1024, 5.0f));
    const u64 v0 = t.version({0, 0});
    GroundDamage game;
    GIANT_CHECK(!game.press(t, {2, 0}, Terrain::Heights(1024, 1.0f))); // no tile there
    GIANT_CHECK(!game.press(t, {0, 0}, Terrain::Heights(16, 1.0f)));   // another size
    GIANT_CHECK(game.tiles() == 0 && t.version({0, 0}) == v0);
    GIANT_CHECK(game.press(t, {0, 0}, Terrain::Heights(1024, 3.0f)));
    const u64 pressed = t.version({0, 0});
    GIANT_CHECK(pressed != v0 && t.height_at(10.0, 10.0).value() == 3.0);
    GIANT_CHECK((game.ours_tiles(t) == std::vector<CellCoord>{{0, 0}}));
    // Pressed again: still kept aside as authored.
    GIANT_CHECK(game.press(t, {0, 0}, Terrain::Heights(1024, 2.0f)));
    const u64 game_v = t.version({0, 0});
    // A simulation's dents over it go back to the game's ground.
    GroundDamage sim;
    Dent d;
    d.radius = 8.0;
    d.depth = 1.0f;
    std::vector<CellCoord> changed;
    sim.dent(t, d, 10.0, 10.0, changed);
    GIANT_CHECK(t.height_at(10.0, 10.0).value() < 2.0 && game.ours_tiles(t).empty());
    // A save: both lifted (the simulation's first), the ground as authored, then both put back.
    sim.lift(t);
    game.lift(t);
    GIANT_CHECK(t.version({0, 0}) == v0 && t.height_at(10.0, 10.0).value() == 5.0);
    game.put_back(t);
    GIANT_CHECK(t.version({0, 0}) == game_v);
    sim.put_back(t);
    GIANT_CHECK(t.height_at(10.0, 10.0).value() < 2.0);
    GIANT_CHECK(sim.restore(t) == 1 && t.version({0, 0}) == game_v && t.height_at(10.0, 10.0).value() == 2.0);
    GIANT_CHECK((game.ours_tiles(t) == std::vector<CellCoord>{{0, 0}}));
    GIANT_CHECK(game.restore(t) == 1 && t.version({0, 0}) == v0 && t.height_at(10.0, 10.0).value() == 5.0);
    (void)pressed;
}

GIANT_TEST("terrain paint: kept per tile apart from heights, with its own versions and changes") {
    Terrain t;
    t.set_samples(8);
    const usize bytes = 64 * k_paint_channels;
    GIANT_CHECK(t.modify_paint({0, 0}) == nullptr && !t.set_paint({0, 0}, Terrain::Paint(bytes, 1))); // no tile
    t.set({0, 0}, Terrain::Heights(64, 1.0f));
    t.set({1, 0}, Terrain::Heights(64, 1.0f));
    const u64 height_version = t.version({0, 0});
    (void)t.take_changes();
    (void)t.take_paint_changes(); // "all" from being made
    GIANT_CHECK(t.paint({0, 0}) == nullptr && t.paint_version({0, 0}) == 0);
    Terrain::Paint* p = t.modify_paint({0, 0});
    GIANT_CHECK(p != nullptr && p->size() == bytes && std::all_of(p->begin(), p->end(), [](u8 w) { return w == 0; }));
    (*p)[5] = 200;
    const u64 v1 = t.paint_version({0, 0});
    GIANT_CHECK(v1 != 0);
    // Heights, their version and their changes are untouched.
    GIANT_CHECK(t.version({0, 0}) == height_version);
    const TerrainChanges heights = t.take_changes();
    GIANT_CHECK(!heights.all && heights.tiles.empty());
    TerrainChanges painted = t.take_paint_changes();
    GIANT_CHECK(!painted.all && painted.tiles.size() == 1 && painted.tiles[0] == (CellCoord{0, 0}));
    // A copy keeps paint and versions; a restore puts the old version back.
    Terrain copy = t;
    GIANT_CHECK(copy.paint({0, 0}) && copy.paint({0, 0})->at(5) == 200 && copy.paint_version({0, 0}) == v1);
    GIANT_CHECK(copy.take_paint_changes().all);
    Terrain::Paint other(bytes, 0);
    other[0] = 9;
    GIANT_CHECK(t.set_paint({0, 0}, other) && t.paint_version({0, 0}) != v1);
    GIANT_CHECK(t.restore_paint({0, 0}, *copy.paint({0, 0}), v1) && t.paint_version({0, 0}) == v1);
    GIANT_CHECK(*t.paint({0, 0}) == *copy.paint({0, 0}));
    // All zero, or empty, is no paint.
    GIANT_CHECK(t.set_paint({0, 0}, Terrain::Paint(bytes, 0)) && t.paint({0, 0}) == nullptr &&
                t.paint_version({0, 0}) == 0);
    GIANT_CHECK(t.set_paint({1, 0}, other) && t.paint({1, 0}) != nullptr);
    GIANT_CHECK(t.set_paint({1, 0}, {}) && t.paint({1, 0}) == nullptr);
    // Removing a tile drops its paint, as a paint change.
    GIANT_CHECK(t.set_paint({1, 0}, other));
    (void)t.take_paint_changes();
    GIANT_CHECK(t.remove({1, 0}) && t.paint({1, 0}) == nullptr && t.paint_version({1, 0}) == 0);
    painted = t.take_paint_changes();
    GIANT_CHECK(painted.tiles.size() == 1 && painted.tiles[0] == (CellCoord{1, 0}));
    t.set({1, 0}, Terrain::Heights(64, 1.0f));
    GIANT_CHECK(t.paint({1, 0}) == nullptr); // a new tile there starts unpainted
    t.clear();
    GIANT_CHECK(t.paints().empty());
}

GIANT_TEST("terrain paint: saved with the scene's tiles as hex rows, exactly; bad rows are refused") {
    Scene s;
    s.terrain.set_samples(8);
    s.terrain.set({0, 0}, Terrain::Heights(64, 0.0f));
    s.terrain.set({-1, 3}, Terrain::Heights(64, 2.0f));
    Terrain::Paint p(64 * k_paint_channels, 0);
    for (usize k = 0; k < p.size(); k += 3) p[k] = static_cast<u8>(k * 7);
    p[1] = 255;
    GIANT_CHECK(s.terrain.set_paint({-1, 3}, p));
    const std::string text = save_scene(s);
    GIANT_CHECK(contains(text, "\"paint\""));
    Scene back;
    GIANT_CHECK(!load_scene(text, back).has_value());
    GIANT_CHECK(back.terrain.paint({-1, 3}) && *back.terrain.paint({-1, 3}) == p);
    GIANT_CHECK(back.terrain.paint({0, 0}) == nullptr);
    GIANT_CHECK(save_scene(back) == text);

    // 8 samples * 8 bytes * 2 digits = 128 digits a row.
    const auto with_paint = [](const std::string& rows) {
        return std::string(R"({"format": "giant-scene", "version": 1, "terrain": {"samples": 8, "tiles": [{"cell": [0, 0], )") +
               R"("heights": )" + rows_of("0 0 0 0 0 0 0 0") + R"(, "paint": )" + rows + "}]}}";
    };
    const std::string row(128, 'a');
    GIANT_CHECK(load_error(with_paint(rows_of(row.c_str()))).empty());
    std::string upper = row;
    upper[0] = 'F';
    GIANT_CHECK(load_error(with_paint(rows_of(upper.c_str()))).empty()); // either case
    std::string bad = row;
    bad[7] = 'g';
    GIANT_CHECK(contains(load_error(with_paint(rows_of(bad.c_str()))), "hex"));
    GIANT_CHECK(contains(load_error(with_paint(rows_of(std::string(126, 'a').c_str()))), "must be 128 hex digits"));
    GIANT_CHECK(contains(load_error(with_paint(rows_of(row.c_str(), 7))), "must be 8 rows"));
    // All zero reads as no paint.
    Scene none;
    GIANT_CHECK(!load_scene(with_paint(rows_of(std::string(128, '0').c_str())), none).has_value());
    GIANT_CHECK(none.terrain.size() == 1 && none.terrain.paint({0, 0}) == nullptr);
}

GIANT_TEST("terrain brush: paint raises one layer's weight towards full, erase takes it off, across tiles") {
    Terrain t;
    t.set_samples(16); // 4 m apart
    t.set({0, 0}, Terrain::Heights(256, 1.0f));
    t.set({1, 0}, Terrain::Heights(256, 1.0f));
    Brush b;
    b.radius = 10.0;
    b.strength = 0.5f;
    b.falloff = 0.0f;
    const auto weight = [&t](CellCoord c, usize i, usize j, u32 layer) -> int {
        const Terrain::Paint* p = t.paint(c);
        return p == nullptr ? 0 : (*p)[(j * 16 + i) * k_paint_channels + layer - 1];
    };
    std::vector<CellCoord> changed;
    const u64 heights = t.version({0, 0});
    apply_paint(t, b, 2, false, 64.0, 8.0, changed); // on the border of the two tiles
    GIANT_CHECK(changed.size() == 2);
    GIANT_CHECK(weight({1, 0}, 0, 2, 2) == 128 && weight({0, 0}, 14, 2, 2) == 128); // half way, rounded up
    GIANT_CHECK(weight({1, 0}, 3, 2, 2) == 0);                                     // 12 m away: out of reach
    GIANT_CHECK(weight({1, 0}, 0, 2, 1) == 0 && weight({1, 0}, 0, 2, 3) == 0);       // other layers untouched
    GIANT_CHECK(t.version({0, 0}) == heights);                                        // no heights changed
    apply_paint(t, b, 2, false, 64.0, 8.0, changed);
    GIANT_CHECK(weight({1, 0}, 0, 2, 2) == 192);
    // A light brush still gets all the way.
    b.strength = 0.01f;
    for (int k = 0; k < 400; ++k) apply_paint(t, b, 2, false, 64.0, 8.0, changed);
    GIANT_CHECK(weight({1, 0}, 0, 2, 2) == 255);
    // Full: another dab changes nothing and touches no tile.
    changed.clear();
    const u64 painted = t.paint_version({1, 0});
    apply_paint(t, b, 2, false, 64.0, 8.0, changed);
    GIANT_CHECK(changed.empty() && t.paint_version({1, 0}) == painted);
    // Strength past 1 counts as 1; layers outside 1 to 7 do nothing.
    b.strength = 50.0f;
    apply_paint(t, b, 7, false, 64.0, 8.0, changed);
    GIANT_CHECK(weight({1, 0}, 0, 2, 7) == 255);
    changed.clear();
    apply_paint(t, b, 0, false, 64.0, 8.0, changed);
    apply_paint(t, b, 8, false, 64.0, 8.0, changed);
    GIANT_CHECK(changed.empty());
    // Erasing everything there was leaves no paint at all.
    apply_paint(t, b, 2, true, 64.0, 8.0, changed);
    GIANT_CHECK(weight({1, 0}, 0, 2, 2) == 0 && weight({1, 0}, 0, 2, 7) == 255);
    changed.clear();
    apply_paint(t, b, 7, true, 64.0, 8.0, changed);
    GIANT_CHECK(changed.size() == 2 && t.paint({1, 0}) != nullptr); // all 0, still kept until dropped
    drop_empty_paint(t, changed);
    GIANT_CHECK(t.paint({0, 0}) == nullptr && t.paint({1, 0}) == nullptr && t.paint_version({1, 0}) == 0);

    // Erasing unpainted ground, or painting where there is no tile, changes nothing.
    changed.clear();
    apply_paint(t, b, 2, true, 64.0, 8.0, changed);
    apply_paint(t, b, 2, false, 500.0, 500.0, changed);
    GIANT_CHECK(changed.empty() && t.paints().empty());
    // A stroke over both tiles erasing all of one: only that one's paint goes.
    apply_paint(t, b, 3, false, 64.0, 8.0, changed);
    apply_paint(t, b, 3, true, 60.0, 8.0, changed); // (0, 0) erased, (1, 0) keeps x = 72
    drop_empty_paint(t, std::vector<CellCoord>{{0, 0}, {1, 0}, {9, 9}});
    GIANT_CHECK(t.paint({0, 0}) == nullptr && t.paint({1, 0}) != nullptr && weight({1, 0}, 2, 2, 3) == 255);
}

// --- Big edits on the workers -------------------------------------------------

GIANT_TEST("hills: a row is, bit for bit, its samples one at a time, at any start, step and length") {
    world::HillsSettings hills;
    hills.base = 12.0f;
    hills.amplitude = 150.0f;
    hills.size = 37.0f; // (small: lattice lines crossed many times a row)
    hills.octaves = 8;
    hills.seed = 7;
    for (const double x0 : {-6400.0, -0.75, 0.0, 9000000.5}) {
        for (const double step : {0.5, 1.0, 8.0}) {
            for (const usize count : {usize{1}, usize{127}, usize{128}, usize{129}, usize{300}}) {
                std::vector<float> row(count);
                const double z = x0 * 0.37 + step;
                world::hills_row(hills, x0, step, z, row);
                bool same = true;
                for (usize i = 0; i < count; ++i) {
                    same = same && row[i] == world::hills_height(hills, x0 + static_cast<double>(i) * step, z);
                }
                GIANT_CHECK(same);
            }
        }
    }
    // The heights the hills had before rows were, worked out here a sample at a time (a scene's hills do not move).
    const auto lattice = [](i64 x, i64 z, u32 seed) {
        u64 h = static_cast<u64>(x) * 0x9E3779B97F4A7C15ull ^ static_cast<u64>(z) * 0xC2B2AE3D27D4EB4Full ^
                (u64{seed} + 0x165667B19E3779F9ull) * 0x27D4EB2F165667C5ull;
        h ^= h >> 31;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 29;
        return static_cast<double>(h >> 11) * (2.0 / 9007199254740992.0) - 1.0;
    };
    const auto noise = [&](double x, double z, u32 seed) {
        const double fx = std::floor(x);
        const double fz = std::floor(z);
        const i64 ix = static_cast<i64>(fx);
        const i64 iz = static_cast<i64>(fz);
        const auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
        const double a = fade(x - fx);
        const double b = fade(z - fz);
        const double low = lattice(ix, iz, seed) + (lattice(ix + 1, iz, seed) - lattice(ix, iz, seed)) * a;
        const double high = lattice(ix, iz + 1, seed) + (lattice(ix + 1, iz + 1, seed) - lattice(ix, iz + 1, seed)) * a;
        return low + (high - low) * b;
    };
    usize differ = 0;
    for (int k = 0; k < 2000; ++k) {
        const double x = k * 13.37 - 9000.0, z = 4000.0 - k * 7.77;
        double sum = 0.0, weight = 0.0, scale = 1.0, amplitude = 1.0;
        for (u32 o = 0; o < hills.octaves; ++o) {
            sum += amplitude * noise(x * scale / 37.0, z * scale / 37.0, hills.seed + o * 7919u);
            weight += amplitude;
            scale *= 2.0;
            amplitude *= 0.5;
        }
        const auto was = static_cast<float>(12.0 + 150.0 * sum / weight);
        // (A compiler may join a multiply and an add in one of the two: a last bit, no more.)
        differ += std::fabs(was - world::hills_height(hills, x, z)) > 1e-4f ? usize{1} : usize{0};
    }
    GIANT_CHECK(differ == 0);
}

GIANT_TEST("terrain brush: a big dab on the workers is the dab on one thread, heights and paint, every op") {
    const auto ground = [] {
        Terrain t;
        t.set_samples(16);
        world::HillsSettings hills;
        hills.amplitude = 40.0f;
        hills.size = 90.0f;
        for (i32 z = -4; z <= 4; ++z) {
            for (i32 x = -4; x <= 4; ++x) {
                if (x == 2 && z == -1) continue; // (a hole in the ground: smooth reads round it)
                Terrain::Heights h(16 * 16);
                for (usize j = 0; j < 16; ++j) {
                    world::hills_row(hills, x * world::k_cell_size, 4.0, z * world::k_cell_size + static_cast<double>(j) * 4.0,
                                     {h.data() + j * 16, 16});
                }
                t.set({x, z}, std::move(h));
            }
        }
        return t;
    };
    JobSystem jobs(3);
    for (const world::BrushOp op : {world::BrushOp::raise, world::BrushOp::lower, world::BrushOp::smooth, world::BrushOp::flatten}) {
        Terrain one = ground();
        Terrain many = ground();
        world::Brush brush;
        brush.op = op;
        brush.radius = 230.0;
        brush.strength = op == world::BrushOp::raise || op == world::BrushOp::lower ? 25.0f : 0.7f;
        brush.height = 5.0f;
        std::vector<CellCoord> changed_one, changed_many;
        for (int dab = 0; dab < 3; ++dab) {
            world::apply_brush(one, brush, 11.0 + dab * 30.0, -20.5, changed_one);
            world::apply_brush(many, brush, 11.0 + dab * 30.0, -20.5, changed_many, &jobs);
        }
        GIANT_CHECK(changed_one == changed_many && changed_one.size() > 3 * 8);
        bool same = one.size() == many.size();
        for (const auto& [cell, heights] : one.tiles()) same = same && *many.find(cell) == heights;
        GIANT_CHECK(same);
    }
    Terrain one = ground();
    Terrain many = ground();
    world::Brush brush;
    brush.radius = 200.0;
    brush.strength = 0.6f;
    std::vector<CellCoord> changed_one, changed_many;
    world::apply_paint(one, brush, 3, false, 5.0, 9.0, changed_one);
    world::apply_paint(many, brush, 3, false, 5.0, 9.0, changed_many, &jobs);
    brush.radius = 120.0;
    world::apply_paint(one, brush, 3, true, 40.0, 9.0, changed_one);
    world::apply_paint(many, brush, 3, true, 40.0, 9.0, changed_many, &jobs);
    GIANT_CHECK(changed_one == changed_many && changed_one.size() > 16);
    bool same = true;
    usize painted = 0;
    for (const auto& [cell, heights] : one.tiles()) {
        const Terrain::Paint* a = one.paint(cell);
        const Terrain::Paint* b = many.paint(cell);
        same = same && (a == nullptr) == (b == nullptr) && (a == nullptr || *a == *b);
        painted += a != nullptr ? usize{1} : usize{0};
    }
    GIANT_CHECK(same && painted > 8);
}

GIANT_TEST("height maps: a big RAW map read on the workers is the map read on one thread") {
    const u32 side = 1100;
    std::vector<u8> bytes(usize{side} * side * 2);
    for (usize k = 0; k < bytes.size(); ++k) bytes[k] = static_cast<u8>((k * 2654435761u) >> 13);
    world::HeightMap one, many;
    JobSystem jobs(3);
    GIANT_CHECK(!world::read_height_map(bytes, ".r16", one));
    GIANT_CHECK(!world::read_height_map(bytes, ".r16", many, &jobs));
    GIANT_CHECK(one.width == side && many.width == side && one.values == many.values);
}

GIANT_TEST("terrain patches: a patch is one of sixteen ways to lie, its edges thin, each way a fair share, the same a period on") {
    usize ways[k_terrain_patch_ways] = {};
    usize edges = 0;
    usize samples = 0;
    for (double z = -200.0; z < 200.0; z += 0.37) {
        for (double x = -200.0; x < 200.0; x += 0.41) {
            const TerrainPatch p = terrain_patch(x, z, 4.0f);
            GIANT_CHECK(p.turn >= 0.0f && p.turn <= 1.0f && p.shift >= 0.0f && p.shift <= 1.0f);
            ++samples;
            GIANT_CHECK(p.shift2 >= 0.0f && p.shift2 <= 1.0f && p.half >= 0.0f && p.half <= 1.0f);
            const float four[4] = {p.turn, p.shift, p.shift2, p.half};
            u32 between = 0;
            u32 way = 0;
            float sum = 0.0f;
            for (u32 k = 0; k < 4; ++k) {
                between += four[k] != 0.0f && four[k] != 1.0f ? 1u : 0u;
                way |= four[k] == 1.0f ? 1u << k : 0u;
            }
            u32 lying = 0;
            for (u32 w = 0; w < k_terrain_patch_ways; ++w) {
                sum += p.weight(w);
                lying += p.weight(w) > 0.0f ? 1u : 0u;
            }
            // Two rules' edges at most cross: four ways at most at a place (the renderer's four samples).
            GIANT_CHECK(between <= 2 && lying == (1u << between) && std::abs(sum - 1.0f) < 1e-5f);
            if (between != 0) {
                ++edges;
            } else {
                ++ways[way];
            }
        }
    }
    // (The edges are where the renderer samples twice: kept to a seventh of the ground (about a tenth).)
    GIANT_CHECK(edges * 7 < samples);
    for (const usize w : ways) GIANT_CHECK(w * 40 > samples && w * 10 < samples);
    // The patches repeat with the renderer's period (its camera offset wraps there), on both axes.
    for (const double x : {-37.25, 3.5, 911.125}) {
        const TerrainPatch a = terrain_patch(x, 17.75, 4.0f);
        const TerrainPatch b = terrain_patch(x + k_terrain_patch_period, 17.75 - 2.0 * k_terrain_patch_period, 4.0f);
        GIANT_CHECK(std::abs(a.turn - b.turn) < 1e-3f && std::abs(a.shift - b.shift) < 1e-3f);
        GIANT_CHECK(std::abs(a.shift2 - b.shift2) < 1e-3f && std::abs(a.half - b.half) < 1e-3f);
    }
    // A patch is about a repeat across whatever the tiling: 0.9 repeats a cell (1138 cells a period at 4 m).
    GIANT_CHECK(terrain_patch_cells(4.0f) == 1138 && terrain_patch_cells(1.0f) == 4551 && terrain_patch_cells(1000.0f) == 5);
    // Pinned (terrain.slang's terrain_patch computes the same from the same hash: change both or neither).
    const auto is = [](double x, float turn, float shift) {
        const TerrainPatch p = terrain_patch(x, 20.0, 4.0f);
        return std::abs(p.turn - turn) < 2e-3f && std::abs(p.shift - shift) < 2e-3f;
    };
    // (Both noises, each on an edge and off it, and a place under zero.)
    GIANT_CHECK(is(7.5, 0.0f, 0.5916f) && is(7.7, 0.0f, 0.1367f) && is(2.2, 1.0f, 0.5266f) && is(20.0, 1.0f, 1.0f) && is(35.4, 0.7184f, 1.0f));
    GIANT_CHECK(is(18.0, 1.0f, 0.0f) && is(4.5, 0.0f, 1.0f) && is(-3.3, 1.0f, 0.0f));
    const auto more = [](double x, float shift2, float half) {
        const TerrainPatch p = terrain_patch(x, 20.0, 4.0f);
        return std::abs(p.shift2 - shift2) < 2e-3f && std::abs(p.half - half) < 2e-3f;
    };
    GIANT_CHECK(more(4.4, 0.6155f, 0.0f) && more(24.8, 1.0f, 0.2132f) && more(20.0, 0.0f, 1.0f) && more(-3.3, 0.0f, 0.0f) && more(77.7, 1.0f, 1.0f));
    // The last hundredths of an edge are one way (no second sample for them).
    for (double x = 0.0; x < 80.0; x += 0.013) {
        const TerrainPatch p = terrain_patch(x, 33.3, 4.0f);
        GIANT_CHECK((p.turn == 0.0f || p.turn >= 0.02f) && (p.turn == 1.0f || p.turn <= 0.98f));
        GIANT_CHECK((p.shift == 0.0f || p.shift >= 0.02f) && (p.shift == 1.0f || p.shift <= 0.98f));
        GIANT_CHECK((p.shift2 == 0.0f || p.shift2 >= 0.02f) && (p.shift2 == 1.0f || p.shift2 <= 0.98f));
        GIANT_CHECK((p.half == 0.0f || p.half >= 0.02f) && (p.half == 1.0f || p.half <= 0.98f));
    }
}

GIANT_TEST("terrain patches: across an edge the higher image wins, shares add up to 1, plain where not sharp") {
    const auto sum = [](const std::array<float, 4>& a) { return a[0] + a[1] + a[2] + a[3]; };
    // Mid-edge, two ways: the higher image takes it all; the same height shares it evenly.
    std::array<float, 4> s = terrain_patch_shares({0.5f, 0.5f, 0.0f, 0.0f}, {0.8f, 0.3f, 0.0f, 0.0f}, 1.0f);
    GIANT_CHECK(s[0] > 0.999f && s[1] < 0.001f && s[2] == 0.0f && s[3] == 0.0f);
    s = terrain_patch_shares({0.5f, 0.5f, 0.0f, 0.0f}, {0.4f, 0.4f, 0.0f, 0.0f}, 1.0f);
    GIANT_CHECK(std::abs(s[0] - 0.5f) < 1e-5f && std::abs(s[1] - 0.5f) < 1e-5f);
    // A way not there never shows, however high its (unread) image.
    s = terrain_patch_shares({0.7f, 0.3f, 0.0f, 0.0f}, {0.2f, 0.2f, 1.0f, 1.0f}, 1.0f);
    GIANT_CHECK(s[2] == 0.0f && s[3] == 0.0f && std::abs(sum(s) - 1.0f) < 1e-5f);
    // Deep in its own patch a way keeps it against the highest stone of the other's: where a way
    // ends (the renderer drops it under 0.02) it shows nothing, so no line is cut through a stone there.
    s = terrain_patch_shares({0.05f, 0.95f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, 1.0f);
    GIANT_CHECK(s[1] == 1.0f && s[0] == 0.0f);
    s = terrain_patch_shares({0.02f, 0.98f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, 1.0f);
    GIANT_CHECK(s[1] == 1.0f && s[0] == 0.0f);
    // (Nearer the middle the highest stone does reach over: all of it from three tenths on; before
    // that it fades in over a wide step, so it ends softly and not on a line.)
    s = terrain_patch_shares({0.3f, 0.7f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, 1.0f);
    GIANT_CHECK(s[0] > 0.999f);
    s = terrain_patch_shares({0.15f, 0.85f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, 1.0f);
    GIANT_CHECK(s[0] > 0.1f && s[0] < 0.9f);
    // Four ways with heights close together: all within the soft step show, adding up to 1.
    s = terrain_patch_shares({0.25f, 0.25f, 0.25f, 0.25f}, {0.5f, 0.45f, 0.4f, 0.0f}, 1.0f);
    GIANT_CHECK(s[0] > s[1] && s[1] > s[2] && s[2] > 0.0f && s[3] == 0.0f && std::abs(sum(s) - 1.0f) < 1e-5f);
    // One way alone: all of it. Not sharp: the plain shares; half sharp: half way there.
    s = terrain_patch_shares({1.0f, 0.0f, 0.0f, 0.0f}, {0.1f, 0.9f, 0.9f, 0.9f}, 1.0f);
    GIANT_CHECK(s[0] == 1.0f && s[1] == 0.0f);
    const std::array<float, 4> plain{0.4f, 0.3f, 0.2f, 0.1f}, heights{0.1f, 0.9f, 0.5f, 0.5f};
    s = terrain_patch_shares(plain, heights, 0.0f);
    GIANT_CHECK(s == plain);
    const std::array<float, 4> full = terrain_patch_shares(plain, heights, 1.0f);
    s = terrain_patch_shares(plain, heights, 0.5f);
    GIANT_CHECK(full[1] > 0.99f && std::abs(sum(full) - 1.0f) < 1e-5f); // (four ways: the highest takes it)
    for (usize i = 0; i < 4; ++i) GIANT_CHECK(std::abs(s[i] - 0.5f * (plain[i] + full[i])) < 1e-5f);
    // No jump along the way across an edge: a small step in the shares moves the result by little
    // (at most the step over the soft part, and a bit).
    // (Also with the highest stone against the lowest, and the other way round.)
    float worst = 0.0f;
    for (const float lead : {0.4f, 1.0f, -1.0f, 0.0f}) {
        const std::array<float, 4> h{std::max(lead, 0.0f), std::max(-lead, 0.0f), 0.0f, 0.0f};
        std::array<float, 4> before = terrain_patch_shares({0.0f, 1.0f, 0.0f, 0.0f}, h, 1.0f);
        GIANT_CHECK(before[0] == 0.0f);
        for (int i = 1; i <= 1000; ++i) {
            const float a = static_cast<float>(i) / 1000.0f;
            const std::array<float, 4> now = terrain_patch_shares({a, 1.0f - a, 0.0f, 0.0f}, h, 1.0f);
            worst = std::max(worst, std::abs(now[0] - before[0]));
            GIANT_CHECK(now[0] >= before[0] - 1e-6f); // (more of a way's patch never shows less of it)
            before = now;
        }
        GIANT_CHECK(before[0] == 1.0f);
    }
    std::printf("    largest step across an edge in 1000: %.4f\n", static_cast<double>(worst));
    GIANT_CHECK(worst < 0.03f);
}

GIANT_TEST("terrain patches: a way's place in the images: turned a quarter, moved, both; off without far tiling") {
    double u = 0.0, v = 0.0;
    terrain_patch_uv(0, 6.0, 10.0, 4.0, u, v);
    GIANT_CHECK(u == 1.5 && v == 2.5);
    terrain_patch_uv(1, 6.0, 10.0, 4.0, u, v);
    GIANT_CHECK(std::abs(u - 2.87) < 1e-12 && std::abs(v + 0.89) < 1e-12); // u along +z, v along -x
    terrain_patch_uv(2, 6.0, 10.0, 4.0, u, v);
    GIANT_CHECK(std::abs(u - 1.97) < 1e-12 && std::abs(v - 3.03) < 1e-12);
    terrain_patch_uv(3, 6.0, 10.0, 4.0, u, v);
    GIANT_CHECK(std::abs(u - 3.34) < 1e-12 && std::abs(v + 0.36) < 1e-12);
    terrain_patch_uv(4, 6.0, 10.0, 4.0, u, v); // moved again
    GIANT_CHECK(std::abs(u - 1.75) < 1e-12 && std::abs(v - 3.25) < 1e-12);
    terrain_patch_uv(8, 6.0, 10.0, 4.0, u, v); // turned a half: u along -x, v along -z
    GIANT_CHECK(std::abs(u + 1.31) < 1e-12 && std::abs(v + 1.79) < 1e-12);
    terrain_patch_uv(15, 6.0, 10.0, 4.0, u, v); // all four: u along -z, v along +x
    GIANT_CHECK(std::abs(u - (0.19 - 2.87 + 0.72)) < 1e-12 && std::abs(v - (0.71 + 0.89 + 1.28)) < 1e-12);
    TerrainLayer layer;
    GIANT_CHECK(terrain_layer_patches(layer)); // (far tiling is 5 by default)
    layer.far_tiling = 1.0f;
    GIANT_CHECK(!terrain_layer_patches(layer));
    layer.far_tiling = 1.5f;
    GIANT_CHECK(terrain_layer_patches(layer));
    layer.patches = false; // (a pattern with a direction: wind ripples, paving)
    GIANT_CHECK(!terrain_layer_patches(layer));
}

// --- Holes (a cave's or a dungeon's mouth) ----------------------------------------

namespace {
// Samples of `t` that are holes, counted.
usize holes_in(const Terrain& t) {
    usize n = 0;
    for (const auto& [cell, h] : t.tiles()) n += static_cast<usize>(std::count_if(h.begin(), h.end(), [](float v) { return std::isnan(v); }));
    return n;
}
} // namespace

GIANT_TEST("terrain holes: none in a triangle with a corner in one, ground right beside it") {
    Terrain t;
    t.set_samples(8); // 8 m apart
    Terrain::Heights h(64, 10.0f);
    h[3 * 8 + 3] = std::numeric_limits<float>::quiet_NaN(); // sample (3, 3): at (24, 24)
    t.set({0, 0}, h);
    GIANT_CHECK(!t.sample(3, 3).has_value() && t.sample(4, 3).value() == 10.0f);
    // The six triangles round (24, 24) are gone; the rest of their squares' neighbours stand.
    GIANT_CHECK(!t.height_at(24.0, 24.0).has_value());
    GIANT_CHECK(!t.height_at(20.0, 22.0).has_value()); // square (2, 2), upper triangle: corner (3, 3)
    GIANT_CHECK(!t.height_at(26.0, 30.0).has_value()); // square (3, 3), b >= a: corners (3,3) (3,4) (4,4)
    // Square (3, 2)'s triangle off the diagonal ((3,2) (4,2) (4,3)) has no corner in it: ground.
    GIANT_CHECK(t.height_at(30.0, 18.0).value() == 10.0);
    // Square (2, 3)'s upper triangle ((2,3) (2,4) (3,4)): ground.
    GIANT_CHECK(t.height_at(17.0, 31.0).value() == 10.0);
    GIANT_CHECK(t.height_at(4.0, 4.0).value() == 10.0);
}

GIANT_TEST("terrain holes: the hole brush cuts a mouth, other brushes and dents leave it, fill closes it") {
    Terrain t;
    t.set_samples(16); // 4 m apart
    t.set({0, 0}, slope(t, {0, 0}, 20.0f, 0.0f, 0.0f));
    t.set({1, 0}, slope(t, {1, 0}, 20.0f, 0.0f, 0.0f));
    std::vector<CellCoord> changed;
    Brush b;
    b.op = BrushOp::hole;
    b.radius = 10.0;
    b.falloff = 0.5f;
    const u64 before = t.version({0, 0});
    apply_brush(t, b, 64.0, 32.0, changed); // across the two tiles' border
    GIANT_CHECK(changed.size() == 2 && t.version({0, 0}) != before);
    // Where the brush is at least half: the inner 7.5 m.
    GIANT_CHECK(!t.height_at(64.0, 32.0).has_value() && !t.sample(16, 8).has_value());
    GIANT_CHECK(t.height_at(64.0, 50.0).value() == 20.0);
    const usize cut = holes_in(t);
    GIANT_CHECK(cut > 4 && cut < 25);

    // Raise, lower, smooth, flatten and a crater leave the hole a hole (and change no tile only for it).
    for (const BrushOp op : {BrushOp::raise, BrushOp::lower, BrushOp::smooth, BrushOp::flatten}) {
        Brush o;
        o.op = op;
        o.radius = 6.0;
        o.height = 5.0f;
        changed.clear();
        apply_brush(t, o, 64.0, 32.0, changed);
        GIANT_CHECK(holes_in(t) == cut);
        GIANT_CHECK(changed.empty()); // (the dab reaches only the hole)
    }
    changed.clear();
    apply_dent(t, Dent{4.0, 2.0f}, 64.0, 32.0, changed);
    GIANT_CHECK(holes_in(t) == cut);
    // Smoothing beside it reads no hole (no NaN creeps out).
    Brush smooth;
    smooth.op = BrushOp::smooth;
    smooth.radius = 16.0;
    apply_brush(t, smooth, 64.0, 32.0, changed);
    GIANT_CHECK(holes_in(t) == cut);
    for (const auto& [cell, h] : t.tiles()) {
        for (const float v : h) GIANT_CHECK(std::isnan(v) || std::fabs(v - 20.0f) < 2.5f);
    }
    // A second cut over the same place changes nothing.
    changed.clear();
    apply_brush(t, b, 64.0, 32.0, changed);
    GIANT_CHECK(changed.empty() && holes_in(t) == cut);

    // Fill: level with the ground round it (the crater's rim and the smoothing moved it a little).
    Brush fill;
    fill.op = BrushOp::fill;
    fill.radius = 12.0;
    fill.height = -500.0f; // (unused: the dab reaches ground)
    changed.clear();
    apply_brush(t, fill, 64.0, 32.0, changed);
    GIANT_CHECK(holes_in(t) == 0 && changed.size() == 2);
    GIANT_CHECK(std::fabs(t.height_at(64.0, 32.0).value() - 20.0) < 2.5);
    // A fill over ground changes nothing.
    changed.clear();
    apply_brush(t, fill, 64.0, 32.0, changed);
    GIANT_CHECK(changed.empty());
    // A fill reaching no ground at all takes `height`.
    Terrain all;
    all.set_samples(8);
    all.set({0, 0}, Terrain::Heights(64, std::numeric_limits<float>::quiet_NaN()));
    fill.radius = 4.0;
    apply_brush(all, fill, 32.0, 32.0, changed);
    GIANT_CHECK(all.sample(4, 4).value() == -500.0f);
}

GIANT_TEST("terrain holes: kept in scene and cell files and copies, as nan") {
    Scene s;
    s.terrain.set_samples(8);
    Terrain::Heights h(64, 2.5f);
    h[9] = std::numeric_limits<float>::quiet_NaN();
    h[10] = -std::numeric_limits<float>::quiet_NaN(); // ("-nan": written as nan all the same)
    s.terrain.set({3, -1}, h);
    const std::string text = save_scene(s);
    GIANT_CHECK(contains(text, " nan nan ") && !contains(text, "-nan"));
    Scene back;
    GIANT_CHECK(!load_scene(text, back).has_value());
    const Terrain::Heights& got = *back.terrain.find({3, -1});
    GIANT_CHECK(std::isnan(got[9]) && std::isnan(got[10]) && got[11] == 2.5f && holes_in(back.terrain) == 2);
    GIANT_CHECK(save_scene(back) == text);

    const std::string cell = save_cell({3, -1}, {}, &h);
    std::vector<Entity> entities;
    std::optional<Terrain::Heights> heights;
    GIANT_CHECK(!load_cell(cell, {3, -1}, 8, entities, heights).has_value());
    GIANT_CHECK(heights && std::isnan((*heights)[9]) && (*heights)[0] == 2.5f);
    // Still strict: an infinity is no hole.
    std::string inf = text;
    inf.replace(inf.find(" nan nan "), 9, " inf nan ");
    Scene refused;
    GIANT_CHECK(load_scene(inf, refused).has_value());

    const Terrain copy = s.terrain;
    GIANT_CHECK(holes_in(copy) == 2);
}

GIANT_TEST("terrain holes: the far ground stands a mouth's block for ground, a block all hole stays one") {
    const usize n = k_far_samples;
    // A 64-sample tile (1 m) into a level-1 chunk: every 16th sample (4 a side).
    Terrain::Heights tile(64 * 64, 4.0f);
    tile[0] = std::numeric_limits<float>::quiet_NaN();   // the block's own sample: a hole
    tile[1] = 6.0f;                                     // (in that block)
    for (u32 j = 16; j < 32; ++j) {
        for (u32 i = 16; i < 32; ++i) tile[j * 64 + i] = std::numeric_limits<float>::quiet_NaN(); // a block all hole
    }
    Terrain::Heights chunk(n * n, 0.0f);
    far_fill(1, {0, 0}, {0, 0}, &tile, 64, chunk);
    GIANT_CHECK(chunk[0] > 4.0f && chunk[0] < 4.1f); // the block's ground, not a gap
    GIANT_CHECK(std::isnan(chunk[1 * n + 1]));
    GIANT_CHECK(chunk[2] == 4.0f);
}

GIANT_TEST("terrain: a height read in the tile itself is the one its corners' samples give, at edges and holes too") {
    Terrain t;
    const u32 n = t.samples();
    for (i32 cz = -1; cz < 1; ++cz) {
        for (i32 cx = -1; cx < 1; ++cx) {
            Terrain::Heights h(usize{n} * n);
            for (usize k = 0; k < h.size(); ++k) h[k] = static_cast<float>((k * 7919u + static_cast<usize>(cx + 2) * 31u + static_cast<usize>(cz + 2) * 57u) % 101u) * 0.1f;
            h[usize{n} * 3 + 5] = std::numeric_limits<float>::quiet_NaN(); // (a hole)
            t.set({cx, cz}, std::move(h));
        }
    }
    const double s = t.spacing(), side = s * n;
    usize holes = 0, grounds = 0, wrong = 0;
    for (u32 k = 0; k < 40000; ++k) {
        // (Every square's inside, and lines along its edges; the last rows and columns have corners in the next tile.)
        const double x = -side + 2.0 * side * (k % 8 == 0 ? std::floor((k * 0.61803398875 - std::floor(k * 0.61803398875)) * 2.0 * n) / (2.0 * n) : k * 0.61803398875 - std::floor(k * 0.61803398875));
        const double z = -side + 2.0 * side * (k * 0.75487766625 - std::floor(k * 0.75487766625));
        const double u = std::floor(x / s), v = std::floor(z / s), a = x / s - u, b = z / s - v;
        const i64 i = static_cast<i64>(u), j = static_cast<i64>(v);
        const std::optional<float> c00 = t.sample(i, j), c11 = t.sample(i + 1, j + 1), mid = b >= a ? t.sample(i, j + 1) : t.sample(i + 1, j);
        const std::optional<double> got = t.height_at(x, z);
        if (!c00 || !c11 || !mid) {
            // (A corner in a hole: no ground.)
            wrong += got.has_value() ? 1u : 0u;
            ++holes;
            continue;
        }
        const double h00 = *c00, h11 = *c11, m = *mid;
        const double want = b >= a ? h00 + a * (h11 - m) + b * (m - h00) : h00 + a * (m - h00) + b * (h11 - m);
        wrong += !got || std::abs(*got - want) > 1e-6 ? 1u : 0u;
        ++grounds;
    }
    GIANT_CHECK(wrong == 0 && holes > 4 && grounds > 30000);
    // The land's far edge is its last sample's; past it, and at no place at all, no ground.
    GIANT_CHECK(t.height_at(side, 0.25 * side).has_value() && !t.height_at(side + 0.01, 0.0).has_value());
    GIANT_CHECK(!t.height_at(std::numeric_limits<double>::infinity(), 0.0).has_value() && !t.height_at(0.0, -1.0e18).has_value());
}
