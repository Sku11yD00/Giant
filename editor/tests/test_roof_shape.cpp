// Roofs of separate tiles that sag and are sculpted (bent_mesh.cpp, roof_shape.cpp, and their way through a living
// building): what the names say, no gap between what touches, the tiles over all of a slope, and all of it undone, saved,
// resized, broken and let go of.
#include "../src/bent_mesh.h"
#include "../src/building_commands.h"
#include "../src/editor_commands.h"
#include "../src/living_building.h"
#include "../src/mesh_library.h"
#include "../src/roof_shape.h"

#include "giant/core/text.h"
#include "giant/world/scene.h"
#include "gltf_test_files.h"
#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_viewport_commands(commands, state);
        register_building_commands(commands, state);
        register_living_building_commands(commands, state);
        GIANT_CHECK(run("make_grey_box_set").ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        ai::CommandResult r = commands.execute(name, args, {});
        if (!r.ok) std::printf("%s: %s\n", name, r.error.c_str());
        return r;
    }
    void house(double w, double d, const char* roof, u32 storeys = 1, double pitch = 35.0) {
        GIANT_CHECK(run("add_building", {{"set", "grey box"}, {"points", {{0, 0, 0}, {0, 0, d}, {w, 0, d}, {w, 0, 0}}}, {"storeys", storeys}, {"roof", roof}, {"pitch", pitch}}).ok);
    }
    const world::Building& building() const { return state.scene.buildings.back(); }
    std::vector<const world::Entity*> of(const char* role) const {
        std::vector<const world::Entity*> out;
        for (const world::Entity& e : state.scene.entities()) {
            if (e.name == role) out.push_back(&e);
        }
        return out;
    }
};

std::string kept(const world::Scene& scene) {
    Json j = Json::parse(world::save_scene(scene));
    j.erase("next_id");
    return j.dump();
}

// A tile's file: a slab with a picture on it, `size` from its own corner, its tail (the lower end) at +z.
void write_tile(const std::filesystem::path& file, Vec3 size) {
    std::vector<float> p, uv;
    std::vector<u16> idx;
    for (int side = 0; side < 6; ++side) {
        const int axis = side / 2, a = (axis + 1) % 3, b = (axis + 2) % 3;
        const auto first = static_cast<u16>(p.size() / 3);
        for (int i = 0; i < 4; ++i) {
            float c[3] = {};
            c[axis] = side % 2 == 0 ? 0.0f : 1.0f;
            c[a] = (i & 1) != 0 ? 1.0f : 0.0f;
            c[b] = (i & 2) != 0 ? 1.0f : 0.0f;
            for (const float v : {c[0] * size.x, c[1] * size.y, c[2] * size.z}) p.push_back(v);
            uv.push_back(c[a]);
            uv.push_back(c[b]);
        }
        if (side % 2 == 1) for (const int k : {0, 1, 3, 0, 3, 2}) idx.push_back(static_cast<u16>(first + k));
        else for (const int k : {0, 3, 1, 0, 2, 3}) idx.push_back(static_cast<u16>(first + k));
    }
    std::vector<u8> bin;
    geometry::testing::append(bin, p);
    geometry::testing::append(bin, uv);
    geometry::testing::append(bin, idx);
    const usize points = p.size() * sizeof(float), uvs = uv.size() * sizeof(float), indices = idx.size() * sizeof(u16);
    char json[1400];
    std::snprintf(json, sizeof json,
                  R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":%zu}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu}],"accessors":[{"bufferView":0,"componentType":5126,"count":24,"type":"VEC3","min":[0,0,0],"max":[%g,%g,%g]},{"bufferView":1,"componentType":5126,"count":24,"type":"VEC2"},{"bufferView":2,"componentType":5123,"count":36,"type":"SCALAR"}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})",
                  points + uvs + indices, points, points, uvs, points + uvs, indices, static_cast<double>(size.x), static_cast<double>(size.y), static_cast<double>(size.z));
    const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
}

// The corners of what is drawn of an entity's kit while it is whole, in the world.
std::vector<DVec3> drawn(const Fixture& f, const world::Entity& e) {
    std::vector<DVec3> out;
    const world::Kit* kit = f.state.scene.find_kit(e.kit);
    if (kit == nullptr) return out;
    const bool whole = world::has_whole(*kit);
    for (const world::KitPiece& p : kit->pieces) {
        if (whole && !p.whole) continue;
        std::vector<Vec3> own;
        if (p.shape == world::Shape::mesh) {
            const std::optional<geometry::ImportResult> made = MeshLibrary::made_import(p.mesh);
            if (!made) continue;
            for (const auto& v : made->mesh.vertices) own.push_back(v.position);
        } else {
            for (int i = 0; i < 8; ++i) own.push_back({(i & 1) != 0 ? 0.5f : -0.5f, (i & 2) != 0 ? 0.5f : -0.5f, (i & 4) != 0 ? 0.5f : -0.5f});
        }
        for (const Vec3& v : own) {
            const Vec3& s = p.transform.scale;
            const Vec3 a = rotate(p.transform.rotation, Vec3{v.x * s.x, v.y * s.y, v.z * s.z});
            const DVec3 in_kit = p.transform.position + DVec3{static_cast<double>(a.x), static_cast<double>(a.y), static_cast<double>(a.z)};
            const Vec3 b = rotate(e.transform.rotation, Vec3{static_cast<float>(in_kit.x), static_cast<float>(in_kit.y), static_cast<float>(in_kit.z)});
            out.push_back(e.transform.position + DVec3{static_cast<double>(b.x), static_cast<double>(b.y), static_cast<double>(b.z)});
        }
    }
    return out;
}

// Dabs all over a roof, as somebody at play with the brush.
Json dabs(const world::Building& b, double w, double d, std::mt19937& random, int n) {
    std::uniform_real_distribution<double> one(0.0, 1.0);
    Json out = Json::array();
    for (int i = 0; i < n; ++i) {
        const DVec3 p = b.position + DVec3{one(random) * w, 4.0, one(random) * d};
        if (i % 5 == 4) out.push_back({{"at", {p.x, p.y, p.z}}, {"radius", 3.0}, {"by", 0.6}, {"smooth", true}});
        else out.push_back({{"at", {p.x, p.y, p.z}}, {"radius", 1.5 + one(random) * 3.0}, {"by", one(random) - 0.5}});
    }
    return out;
}

} // namespace

GIANT_TEST("roof shape: names of laid and bent meshes say all of it and nothing else is taken for one") {
    std::mt19937 random(5);
    const auto any = [&](i32 lo, i32 hi) { return std::uniform_int_distribution<i32>(lo, hi)(random); };
    for (int n = 0; n < 300; ++n) {
        LaidTiles t;
        t.cover = any(500, 9000);
        t.exposure = any(500, 9000);
        t.lap = any(0, t.exposure);
        t.first = any(-20, 20);
        t.across = any(1, 12);
        t.top = any(0, 20);
        t.rows = any(1, 12);
        t.from_x = any(-9000, 9000);
        t.from_z = any(-9000, 9000);
        t.least_z = any(-t.lap, 0);
        if (n % 2 == 0) {
            t.cut = true;
            t.left = any(-9000, 0);
            t.right = any(1, 90000);
            t.left_slope = any(-90000, 90000);
            t.right_slope = any(-90000, 90000);
        }
        GIANT_CHECK(laid_tiles_ok(t));
        const std::string suffix = laid_suffix(t);
        const auto back = bent_name("@box/300x22x420" + suffix);
        GIANT_CHECK(back && back->mesh == "@box/300x22x420" && back->laid && *back->laid == t && !back->bend);
        Bend b;
        b.from[0] = any(-90000, 0);
        b.to[0] = any(1, 90000);
        b.from[1] = any(-90000, 0);
        b.to[1] = any(1, 90000);
        b.cells[0] = any(1, 6);
        b.cells[1] = any(1, 6);
        for (i32 i = 0; i < (b.cells[0] + 1) * (b.cells[1] + 1); ++i) b.heights.push_back(any(-2000, 2000));
        GIANT_CHECK(bend_ok(b));
        const std::string both = "walls/brick.glb|Wall" + suffix + bend_suffix(b);
        const auto two = bent_name(both);
        GIANT_CHECK(two && two->mesh == "walls/brick.glb|Wall" && two->laid && *two->laid == t && two->bend && *two->bend == b);
        const auto name = MeshLibrary::stretched_name(both);
        GIANT_CHECK(name && name->mesh == "walls/brick.glb|Wall" && name->laid && name->bend);
        GIANT_CHECK(!MeshLibrary::stretched_path(both, {1.0f, 2.0f, 1.0f})); // (no stretch over it)
    }
    for (const char* bad : {"a.glb#laid=", "a.glb#bend=", "a.glb#laid=1", "a.glb#bend=x", "a.glb", "#laid=1,2,3"}) GIANT_CHECK(!bent_name(bad));
    std::string base;
    GIANT_CHECK(made_for_a_roof("grey box: roof bent 0123456789ab", &base) && base == "grey box: roof");
    GIANT_CHECK(made_for_a_roof("t laid 0123456789ab bent 0123456789ab", &base) && base == "t");
    GIANT_CHECK(!made_for_a_roof("my bent tree") && !made_for_a_roof("roof bent 0123456789aX") && !made_for_a_roof(""));
}

GIANT_TEST("roof shape: a slope's tiles cover all of it, in whole rows, and none reaches past its sides") {
    for (const char* roof : {"gable", "hip"}) {
        for (const auto& [w, d] : {std::pair{6.0, 6.0}, std::pair{12.0, 8.0}, std::pair{10.5, 7.3}, std::pair{4.0, 15.0}}) {
            Fixture f;
            f.house(w, d, roof);
            const std::vector<const world::Entity*> tiles = f.of("roof_tile");
            GIANT_CHECK(!tiles.empty());
            const std::optional<RoofFrame> frame = roof_frame_of(f.state, f.building());
            GIANT_CHECK(frame.has_value());
            if (!frame) continue;
            // From above, every point of the roof has a tile over it: a grid of cells, the tiles' triangles drawn in.
            const double cell = 0.05;
            const double x0 = f.building().position.x - 2.0 + 0.0, z0 = f.building().position.z - 2.0;
            double lx = 1e9, lz = 1e9, hx = -1e9, hz = -1e9;
            std::map<std::pair<int, int>, double> top;
            for (const world::Entity* e : tiles) {
                const world::Kit* kit = f.state.scene.find_kit(e->kit);
                GIANT_CHECK(kit != nullptr && world::has_whole(*kit) && f.meshes.find(kit->pieces[0].mesh) != nullptr);
                if (kit == nullptr) continue;
                const auto made = MeshLibrary::made_import(kit->pieces[0].mesh);
                GIANT_CHECK(made && made->ok() && !made->mesh.indices.empty());
                if (!made) continue;
                const auto at = [&](u32 i) {
                    const Vec3 v = rotate(e->transform.rotation, made->mesh.vertices[made->mesh.indices[i]].position);
                    return e->transform.position + DVec3{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
                };
                for (u32 i = 0; i + 2 < made->mesh.indices.size(); i += 3) {
                    const DVec3 a = at(i), b = at(i + 1), c = at(i + 2);
                    for (const DVec3& p : {a, b, c}) {
                        lx = std::min(lx, p.x), hx = std::max(hx, p.x);
                        lz = std::min(lz, p.z), hz = std::max(hz, p.z);
                    }
                    const double area = (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
                    if (std::abs(area) < 1e-9) continue;
                    const int i0 = static_cast<int>(std::floor((std::min({a.x, b.x, c.x}) - x0) / cell)), i1 = static_cast<int>(std::ceil((std::max({a.x, b.x, c.x}) - x0) / cell));
                    const int k0 = static_cast<int>(std::floor((std::min({a.z, b.z, c.z}) - z0) / cell)), k1 = static_cast<int>(std::ceil((std::max({a.z, b.z, c.z}) - z0) / cell));
                    for (int k = k0; k <= k1; ++k) {
                        for (int x = i0; x <= i1; ++x) {
                            const double px = x0 + x * cell + 0.0137, pz = z0 + k * cell + 0.0093;
                            const double u = ((b.x - px) * (c.z - pz) - (b.z - pz) * (c.x - px)) / area, v = ((c.x - px) * (a.z - pz) - (c.z - pz) * (a.x - px)) / area;
                            if (u < -1e-6 || v < -1e-6 || u + v > 1.0 + 1e-6) continue;
                            double& y = top.try_emplace({x, k}, -1e9).first->second;
                            y = std::max(y, a.y * u + b.y * v + c.y * (1.0 - u - v));
                        }
                    }
                }
            }
            // (The roof from above, as the frame has it; in the world the building is not turned.)
            const DVec3 q = f.building().position + frame->corner;
            const double ux = frame->u.x, uz = frame->u.z;
            const double le = frame->length + 2.0 * frame->ends, se = frame->span + 2.0 * frame->eaves;
            usize holes = 0, points = 0, low = 0;
            for (double a = 0.05; a < le - 0.05; a += 0.11) {
                for (double b = 0.05; b < se - 0.05; b += 0.11) {
                    const DVec3 p = q + frame->u * (a - frame->ends) + frame->v * (b - frame->eaves);
                    const int x = static_cast<int>(std::lround((p.x - x0 - 0.0137) / cell)), k = static_cast<int>(std::lround((p.z - z0 - 0.0093) / cell));
                    ++points;
                    auto it = top.find({x, k});
                    // (Between two tiles there is a gap of 3 mm, the slab under it.)
                    for (const auto& [dx, dk] : {std::pair{1, 0}, std::pair{0, 1}, std::pair{-1, 0}, std::pair{0, -1}}) {
                        if (it == top.end()) it = top.find({x + dx, k + dk});
                    }
                    if (it == top.end()) {
                        if (++holes <= 3) std::printf("no tile at %.3f of %.3f along, %.3f of %.3f across\n", a, le, b, se);
                        continue;
                    }
                    const double over = std::min(b - frame->eaves, frame->span + frame->eaves - b);
                    double in = over;
                    if (frame->hip) in = std::min({in, a - frame->ends, frame->length + frame->ends - a});
                    const double surface = f.building().position.y + frame->top + frame->lift + in * frame->climb;
                    if (it->second < surface - 0.06 * (1.0 + frame->climb) || it->second > surface + 0.25) ++low;
                }
            }
            if (holes != 0 || low != 0) std::printf("%s %.1f x %.1f: %zu of %zu points without a tile, %zu with one not on the slope\n", roof, w, d, holes, points, low);
            GIANT_CHECK(holes == 0 && low == 0);
            const double reach_x = std::abs(ux) > 0.5 ? le : se, reach_z = std::abs(uz) > 0.5 ? le : se;
            if (hx - lx > reach_x + 0.4 || hz - lz > reach_z + 0.4) std::printf("%s %.1f x %.1f: tiles over %.2f x %.2f, the roof %.2f x %.2f\n", roof, w, d, hx - lx, hz - lz, reach_x, reach_z);
            GIANT_CHECK(hx - lx <= reach_x + 0.4 && hz - lz <= reach_z + 0.4);
        }
    }
}

GIANT_TEST("roof shape: whatever is done to a roof, what touched still touches and its walls' feet stay") {
    std::mt19937 random(11);
    for (const char* roof : {"gable", "hip"}) {
        Fixture f;
        f.house(12, 8, roof, 2);
        // Where the corners of what is drawn meet on the plain roof...
        const auto corners = [&] {
            std::map<u64, std::vector<DVec3>> out;
            for (const world::Entity& e : f.state.scene.entities()) {
                if (e.name == "roof_tile") continue;
                out[e.building.key] = drawn(f, e);
            }
            return out;
        };
        const auto before = corners();
        const std::optional<RoofFrame> frame = roof_frame_of(f.state, f.building());
        GIANT_CHECK(frame.has_value());
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sag", 0.5}, {"sculpt", dabs(f.building(), 12, 8, random, 30)}}).ok);
        const RoofField field(*frame, f.building().look.sag, f.building().roof_shape);
        GIANT_CHECK(!field.flat());
        const auto after = corners();
        GIANT_CHECK(before.size() == after.size());
        usize bent = 0, wrong = 0;
        double worst = 0.0;
        for (const world::Entity& e : f.state.scene.entities()) {
            if (e.name == "roof_tile") continue;
            const auto at = before.find(e.building.key);
            if (at == before.end() || !made_for_a_roof(e.kit)) continue;
            ++bent;
            // Each corner it has now is one of the field's: what was there, moved by what the field says there.
            const std::vector<DVec3>& now = after.at(e.building.key);
            const bool upright = e.name == "wall" || e.name == "window" || e.name == "door" || e.name == "gable" || e.name == "corner" || e.name == "half_wall";
            for (const DVec3& was : at->second) {
                const DVec3 own = was - f.building().position;
                const double d = upright ? field.wall(own) : field.covering(own);
                double nearest = 1e9;
                for (const DVec3& p : now) {
                    if (std::hypot(p.x - was.x, p.z - was.z) < 0.02) nearest = std::min(nearest, std::abs(p.y - was.y - d));
                }
                worst = std::max(worst, nearest);
                if (nearest > 0.09) ++wrong; // (a slab's or a wall's thickness across its slope goes with its middle)
            }
        }
        std::printf("%s: %zu bent pieces, worst corner %.3f m from the map\n", roof, bent, worst);
        GIANT_CHECK(bent > 20 && wrong == 0);
        for (const world::Entity* e : f.of("wall")) {
            double lowest = 1e9;
            for (const DVec3& p : drawn(f, *e)) lowest = std::min(lowest, p.y);
            const double foot = e->transform.position.y;
            GIANT_CHECK(std::abs(lowest - foot) < 0.02);
        }
    }
}

GIANT_TEST("roof shape: tiles, sag and sculpting are undone, saved, kept through a resize, and cleared without a trace") {
    Fixture f;
    f.house(12, 8, "gable");
    const std::string plain = kept(f.state.scene);
    std::mt19937 random(3);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sculpt", dabs(f.building(), 12, 8, random, 12)}}).ok);
    const std::string sculpted = kept(f.state.scene);
    const std::vector<i16> map = f.building().roof_shape;
    GIANT_CHECK(map.size() == world::k_roof_shape_points && sculpted != plain);
    GIANT_CHECK(f.run("undo").ok && kept(f.state.scene) == plain);
    GIANT_CHECK(f.run("redo").ok && kept(f.state.scene) == sculpted);
    world::Scene again;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), again) && again.buildings == f.state.scene.buildings && kept(again) == sculpted);
    // Wider and back: the map is the same, and so is the roof.
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 2}, {"by", 4.0}}}}).ok);
    GIANT_CHECK(f.building().roof_shape == map && !f.of("roof_tile").empty());
    const auto kits = [&] {
        std::multiset<std::string> out;
        for (const world::Entity& e : f.state.scene.entities()) out.insert(e.kit);
        return out;
    };
    GIANT_CHECK(f.run("undo").ok);
    const auto was = kits();
    const std::vector<world::Kit> kits_then = f.state.scene.kits;
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"storeys", 3}}).ok && f.run("set_building", {{"building", "Building 1"}, {"storeys", 1}}).ok);
    if (const auto now = kits(); now != was) {
        for (const std::string& k : now) {
            if (now.count(k) != was.count(k)) std::printf("now %zu of %s, %zu before\n", now.count(k), k.c_str(), was.count(k));
        }
        for (const std::string& k : was) {
            if (now.count(k) != 0) continue;
            std::printf("gone: %s\n", k.c_str());
            const auto had = std::find_if(kits_then.begin(), kits_then.end(), [&](const world::Kit& kit) { return kit.name == k; });
            for (const world::Kit& kit : f.state.scene.kits) {
                if (kit.name.substr(0, kit.name.size() - 12) != k.substr(0, k.size() - 12) || was.contains(kit.name) || kit.pieces.size() != had->pieces.size()) continue;
                for (usize i = 0; i < kit.pieces.size(); ++i) {
                    const world::KitPiece &a = had->pieces[i], &b = kit.pieces[i];
                    if (a == b) continue;
                    std::printf("  piece %zu:\n   %s\n   %s\n   %.7f %.7f %.7f  %.7f %.7f %.7f\n", i, a.mesh.c_str(), b.mesh.c_str(), a.transform.position.x, a.transform.position.y,
                                a.transform.position.z, b.transform.position.x, b.transform.position.y, b.transform.position.z);
                }
            }
        }
    }
    GIANT_CHECK(kits() == was && f.building().roof_shape == map);
    // No roof to sculpt: kept for when there is one again.
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"roof", "flat"}}).ok && f.of("roof_tile").empty() && f.building().roof_shape == map);
    GIANT_CHECK(!f.run("set_building", {{"building", "Building 1"}, {"sculpt", {{{"at", {0, 0, 0}}, {"by", 1.0}}}}}).ok);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"roof", "gable"}}).ok && kits() == was);
    // Cleared: the plain roof's pieces, and no bent kit stays behind.
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"roof_shape", Json::array()}}).ok && f.building().roof_shape.empty());
    for (const world::Kit& k : f.state.scene.kits) GIANT_CHECK(k.name.find(" bent ") == std::string::npos);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"roof_tiles", false}}).ok && f.of("roof_tile").empty());
    for (const world::Kit& k : f.state.scene.kits) GIANT_CHECK(!made_for_a_roof(k.name));
    for (const Json& bad : {Json{{"sag", -1}}, Json{{"sag", 9}}, Json{{"roof_shape", {1, 2, 3}}}, Json{{"roof_shape", {"x"}}}, Json{{"sculpt", Json::array()}}}) {
        Json args = bad;
        args["building"] = "Building 1";
        GIANT_CHECK(!f.commands.execute("set_building", args, {}).ok);
    }
}

GIANT_TEST("roof shape: a long stroke of the brush leaves few shapes behind, and is quick") {
    Fixture f;
    f.house(16, 10, "gable", 2);
    std::mt19937 random(8);
    const usize before = f.meshes.meshes().size();
    double worst = 0.0, all = 0.0;
    usize most = 0;
    constexpr int k_dabs = 60;
    const DVec3 at = f.building().position + DVec3{4.0, 8.0, 3.0};
    for (int i = 0; i < k_dabs; ++i) {
        // (As the viewport does it: the step before undone, the whole stroke so far made in its place.)
        if (i != 0) GIANT_CHECK(f.run("undo").ok);
        const auto start = std::chrono::steady_clock::now();
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sculpt", {{{"at", {at.x, at.y, at.z}}, {"radius", 3.0}, {"by", 0.02 * (i + 1)}}}}}).ok);
        follow_made_meshes(f.state);
        (void)f.state.scene.take_changes();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        worst = std::max(worst, ms);
        all += ms;
        most = std::max(most, f.meshes.meshes().size());
        for (const world::Kit& k : f.state.scene.kits) {
            if (!made_for_a_roof(k.name)) continue;
            for (const world::KitPiece& p : k.pieces) {
                if (p.shape == world::Shape::mesh) GIANT_CHECK(f.meshes.find(p.mesh) != nullptr);
            }
        }
    }
    std::printf("%d dabs on %u pieces: %.1f ms each, worst %.1f; meshes %zu before, %zu at most\n", k_dabs, f.building().pieces, all / k_dabs, worst, before, most);
    GIANT_CHECK(most < before + 1200);
}

GIANT_TEST("roof shape: a whole house goes to ruin with its tiles, whichever piece is asked; dressed alike another gets its sag, not its sculpting") {
    Fixture f;
    GIANT_CHECK(f.run("build_building", {{"set", "grey box"}, {"points", {{0, 0, 0}, {0, 0, 8}, {12, 0, 8}, {12, 0, 0}}}, {"storeys", 1}, {"roof", "gable"}, {"roof_tiles", true}}).ok);
    const usize all = f.state.scene.entities().size();
    const std::vector<const world::Entity*> tiles = f.of("roof_tile");
    GIANT_CHECK(!tiles.empty());
    const ai::CommandResult r = f.run("set_building_abandoned", {{"id", tiles.front()->id}, {"abandoned", 0.8}});
    GIANT_CHECK(r.ok && r.value.value("building", usize{0}) == all);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    f.house(12, 8, "gable");
    std::mt19937 random(2);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sag", 0.3}, {"sculpt", dabs(f.building(), 12, 8, random, 5)}}).ok);
    GIANT_CHECK(f.run("duplicate_building", {{"building", "Building 1"}}).ok);
    GIANT_CHECK(f.building().roof_shape == f.state.scene.buildings[0].roof_shape && f.building().look.sag == 0.3f);
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", {{50, 0, 0}, {50, 0, 8}, {58, 0, 8}, {58, 0, 0}}}, {"storeys", 1}, {"roof", "gable"}}).ok);
    const std::string last = f.building().name;
    GIANT_CHECK(f.run("copy_building_look", {{"from", "Building 1"}, {"to", {last}}}).ok && f.building().look.sag == 0.3f && f.building().roof_shape.empty());
}

GIANT_TEST("roof shape: a street of sagging houses, each sculpted its own way: how long, how many kits, saved and loaded") {
    Fixture f;
    std::mt19937 random(21);
    const auto ms = [](std::chrono::steady_clock::time_point began) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); };
    auto began = std::chrono::steady_clock::now();
    constexpr int k_houses = 30;
    for (int i = 0; i < k_houses; ++i) {
        const double x = i * 20.0, w = 8.0 + i % 4 * 2.0;
        GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", {{x, 0, 0}, {x, 0, 8}, {x + w, 0, 8}, {x + w, 0, 0}}}, {"storeys", 1 + i % 3}, {"roof", i % 3 == 0 ? "hip" : "gable"}, {"sag", 0.1 * (i % 5)}}).ok);
        if (i % 2 == 0) GIANT_CHECK(f.run("set_building", {{"building", f.building().name}, {"sculpt", dabs(f.building(), w, 8, random, 6)}}).ok);
    }
    std::printf("%d houses, %zu pieces, %zu kits, %zu meshes: %.0f ms\n", k_houses, f.state.scene.entities().size(), f.state.scene.kits.size(), f.meshes.meshes().size(), ms(began));
    began = std::chrono::steady_clock::now();
    const std::string text = world::save_scene(f.state.scene);
    const double saved = ms(began);
    began = std::chrono::steady_clock::now();
    world::Scene again;
    GIANT_CHECK(!world::load_scene(text, again) && again.buildings == f.state.scene.buildings && again.kits.size() == f.state.scene.kits.size());
    std::printf("saved in %.0f ms, loaded in %.0f ms (%zu kB)\n", saved, ms(began), text.size() / 1000);
    while (f.commands.can_undo()) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.state.scene.entities().empty());
}

GIANT_TEST("living buildings: floors and stairs end at the walls, whatever the sides' lengths, and cover the whole floor") {
    for (const auto& [w, d] : {std::pair{14.0, 9.0}, std::pair{10.5, 7.3}, std::pair{5.0, 13.0}, std::pair{12.0, 8.0}, std::pair{4.2, 4.2}, std::pair{3.0, 3.0}}) {
        Fixture f;
        f.house(w, d, "gable", 3);
        double area = 0.0;
        for (const char* role : {"floor", "stairs"}) {
            for (const world::Entity* e : f.of(role)) {
                DVec3 lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
                for (const DVec3& p : drawn(f, *e)) {
                    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
                }
                if (e->name == "floor" && hi.y - lo.y > 0.3) continue; // (the grey box roofs with its slabs)
                if (lo.x < -0.02 || lo.z < -0.02 || hi.x > w + 0.02 || hi.z > d + 0.02) std::printf("%.1f x %.1f: %s from %.2f %.2f to %.2f %.2f\n", w, d, role, lo.x, lo.z, hi.x, hi.z);
                GIANT_CHECK(lo.x >= -0.02 && lo.z >= -0.02 && hi.x <= w + 0.02 && hi.z <= d + 0.02);
                if (e->name == "floor" && hi.y < 0.1) area += (hi.x - lo.x) * (hi.z - lo.z);
            }
        }
        if (std::abs(area - w * d) > 0.05) std::printf("%.1f x %.1f: %.2f square metres of floor\n", w, d, area);
        GIANT_CHECK(std::abs(area - w * d) <= 0.05 && (f.of("stairs").empty() || w > 4.0) && (!f.of("stairs").empty() || w < 5.0));
    }
}

GIANT_TEST("roof shape: a set of files roofs with its own tile, in its own look, in the background too; sculpted and reset; its file gone, it says so") {
    Fixture f;
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_roof_tiles";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    write_tile(folder / "Wall.glb", {4.0f, 3.0f, 0.2f});
    write_tile(folder / "Floor.glb", {4.0f, 0.2f, 4.0f});
    write_tile(folder / "Roof.glb", {4.0f, 0.15f, 4.0f});
    write_tile(folder / "Shingle.glb", {0.4f, 0.03f, 0.5f});
    const std::string path = path_to_utf8(folder);
    GIANT_CHECK(f.run("make_building_set", {{"name", "files"}, {"folder", path}}).ok);
    usize tiles_in_set = 0;
    for (const world::BuildingSet& s : f.state.scene.building_sets) {
        if (s.name == "files") tiles_in_set = world::pieces_of(s, world::BuildingRole::roof_tile).size();
    }
    GIANT_CHECK(tiles_in_set == 1);
    const Json house{{"set", "files"}, {"points", {{0, 0, 0}, {0, 0, 8}, {12, 0, 8}, {12, 0, 0}}}, {"storeys", 2}, {"roof", "gable"}, {"background", true}};
    const auto wait = [&](const char* command, const Json& args) {
        ai::CommandResult r;
        for (int i = 0; i < 4000; ++i) {
            r = f.run(command, args);
            if (!r.ok || !r.value.contains("loading")) break;
            f.meshes.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return r;
    };
    const ai::CommandResult r = wait("add_building", house);
    if (r.value.contains("loading")) std::printf("still: %s\n", r.value.dump().c_str());
    GIANT_CHECK(r.ok && !r.value.contains("loading"));
    if (f.state.scene.buildings.empty()) return;
    const std::vector<const world::Entity*> tiles = f.of("roof_tile");
    GIANT_CHECK(tiles.size() > 10);
    for (const world::Entity* e : tiles) {
        const world::Kit* kit = f.state.scene.find_kit(e->kit);
        GIANT_CHECK(kit != nullptr && kit->pieces[0].mesh.find("Shingle.glb#laid=") != std::string::npos && f.meshes.find(kit->pieces[0].mesh) != nullptr);
        GIANT_CHECK(f.meshes.find(kit->pieces[0].mesh)->has_uvs);
        // (40 cm wide in a module of 4 m: ten a section, near enough, each in its own proportions.)
        const auto of = building_piece_of(f.state.scene, *e);
        GIANT_CHECK(of && of->role == world::BuildingRole::roof_tile);
    }
    const std::string was = kept(f.state.scene);
    std::mt19937 random(4);
    const Json sculpt{{"building", "Building 1"}, {"sag", 0.3}, {"sculpt", dabs(f.building(), 12, 8, random, 10)}, {"background", true}};
    const ai::CommandResult bent = wait("set_building", sculpt);
    GIANT_CHECK(bent.ok && !bent.value.contains("loading") && kept(f.state.scene) != was);
    usize shaped = 0;
    for (const world::Entity& e : f.state.scene.entities()) {
        const world::Kit* kit = f.state.scene.find_kit(e.kit);
        GIANT_CHECK(kit != nullptr);
        if (!made_for_a_roof(e.kit)) continue;
        ++shaped;
        for (const world::KitPiece& p : kit->pieces) GIANT_CHECK(p.shape != world::Shape::mesh || f.meshes.find(p.mesh) != nullptr);
        GIANT_CHECK(building_piece_of(f.state.scene, e).has_value());
    }
    GIANT_CHECK(shaped > tiles.size());
    GIANT_CHECK(f.run("undo").ok && kept(f.state.scene) == was);
    // A brush asking for shape after shape before any is made: only the last one's pieces are still on their way.
    for (int i = 0; i < 12; ++i) {
        const ai::CommandResult one = f.run("set_building", {{"building", "Building 1"}, {"sculpt", dabs(f.building(), 12, 8, random, 3)}, {"background", true}});
        GIANT_CHECK(one.ok && one.value.contains("loading") && one.value["meshes"].size() >= f.meshes.loading().size());
    }
    const ai::CommandResult last = wait("set_building", {{"building", "Building 1"}, {"sag", 0.2}, {"background", true}});
    GIANT_CHECK(last.ok && !last.value.contains("loading") && f.state.roof_meshes_asked.empty());
    GIANT_CHECK(f.run("undo").ok && kept(f.state.scene) == was);
    std::filesystem::remove(folder / "Shingle.glb");
    Fixture g;
    GIANT_CHECK(g.run("make_building_set", {{"name", "files"}, {"files", {path + "/Wall.glb", path + "/Floor.glb", path + "/Roof.glb"}}}).ok);
    Json plain = house;
    plain.erase("background");
    GIANT_CHECK(g.run("add_building", plain).ok && g.of("roof_tile").empty()); // (its roof pieces show their own tiles)
    std::filesystem::remove_all(folder);
}

GIANT_TEST("roof shape: wide modules, narrow and heavy tiles, and steep roofs are tiled from end to end") {
    Fixture f;
    const world::BuildingSet grey = f.state.scene.building_sets.front();
    const auto tiled = [&](double w, double d, float module, float pitch, RoofKind roof, const RoofTile& tile) {
        world::BuildingSet set = grey;
        set.width = module;
        const std::vector<DVec3> points{{0, 0, 0}, {0, 0, d}, {w, 0, d}, {w, 0, 0}};
        return plan_building(set, points, 1, false, roof, pitch, 20000, 0.0, 0, false, false, false, 0.2, 0.4, {}, {}, &tile);
    };
    for (const RoofKind roof : {RoofKind::gable, RoofKind::hip}) {
        for (const auto& [module, cover] : {std::pair{20.0f, 0.3}, std::pair{4.0f, 0.06}, std::pair{4.0f, 0.08}, std::pair{4.0f, 0.065}, std::pair{2.0f, 0.3}, std::pair{4.0f, 4.0}}) {
            for (const float pitch : {5.0f, 35.0f, 75.0f}) {
                RoofTile tile;
                tile.cover = cover;
                const BuildingPlan plan = tiled(static_cast<double>(module) * 2.1, static_cast<double>(module) * 1.7, module, pitch, roof, tile);
                GIANT_CHECK(plan.problem.empty() && !plan.no_room_for_tiles && plan.frame.there());
                // The tiles' area over the slope is the slope's, near enough (they are cut at its sides).
                double covered = 0.0, over_line = 1e9;
                for (const PiecePlace& p : plan.places) {
                    if (!p.laid) continue;
                    const LaidTiles& t = *p.laid;
                    if (t.rows == 1 && t.lap == 0) { // (a row over the ridge or a hip: how far down its own side it ends)
                        const Vec3 down = rotate(*p.turn, Vec3{0.0f, 0.0f, 1.0f});
                        const DVec3 end = p.at + DVec3{static_cast<double>(down.x), static_cast<double>(down.y), static_cast<double>(down.z)} * (t.exposure * 1e-4);
                        const double along = (end.x - plan.frame.corner.x) * plan.frame.v.x + (end.z - plan.frame.corner.z) * plan.frame.v.z;
                        if (roof == RoofKind::gable) over_line = std::min(over_line, std::abs(along - plan.frame.span * 0.5));
                        continue;
                    }
                    for (i32 k = t.top; k < t.top + t.rows; ++k) {
                        constexpr int k_slices = 8;
                        for (int i = 0; i < k_slices; ++i) {
                            const double z = (k + (i + 0.5) / k_slices) * t.exposure * 1e-4, back = (k & 1) != 0 ? 0.5 : 0.0;
                            double a = (t.first - back) * t.cover * 1e-4, b = (t.first + t.across - back) * t.cover * 1e-4;
                            if (t.cut) a = std::max(a, t.left * 1e-4 + t.left_slope * 1e-5 * z), b = std::min(b, t.right * 1e-4 + t.right_slope * 1e-5 * z);
                            covered += std::max(0.0, b - a) * t.exposure * 1e-4 / k_slices;
                        }
                    }
                }
                const double flat = (plan.frame.length + 2.0 * plan.frame.ends) * (plan.frame.span + 2.0 * plan.frame.eaves);
                const double slope = flat / std::cos(static_cast<double>(pitch) * 3.14159265358979 / 180.0);
                if (covered < slope * 0.985 || covered > slope * 1.1 || over_line < 0.01)
                    std::printf("module %.0f, tile %.3f, pitch %.0f, %s: %.1f of %.1f m2, a ridge row ends %.3f m off\n", static_cast<double>(module), cover, static_cast<double>(pitch), roof == RoofKind::hip ? "hip" : "gable", covered, slope, over_line);
                GIANT_CHECK(covered > slope * 0.985 && covered < slope * 1.1 && over_line > 0.01);
            }
        }
    }
    // A scanned tile: fewer of them a section; one far too heavy: none, and it is said, the rest as it would be.
    RoofTile heavy;
    heavy.triangles = 20'000;
    for (const PiecePlace& p : tiled(12, 8, 4.0f, 35.0f, RoofKind::gable, heavy).places) GIANT_CHECK(!p.laid || laid_count(*p.laid) * heavy.triangles <= 900'000);
    heavy.triangles = 300'000;
    const BuildingPlan bare = tiled(12, 8, 4.0f, 35.0f, RoofKind::gable, heavy);
    GIANT_CHECK(bare.problem.empty() && bare.no_room_for_tiles && !bare.places.empty());
    GIANT_CHECK(std::none_of(bare.places.begin(), bare.places.end(), [](const PiecePlace& p) { return p.laid.has_value(); }));
}

GIANT_TEST("roof shape: what lies on one another is moved alike, whatever its height over the slope") {
    std::mt19937 random(5);
    std::uniform_real_distribution<double> one(0.0, 1.0);
    for (const char* roof : {"gable", "hip"}) {
        Fixture f;
        f.house(12, 8, roof);
        const RoofFrame frame = *roof_frame_of(f.state, f.building());
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sag", 0.4}, {"sculpt", dabs(f.building(), 12, 8, random, 25)}}).ok);
        const RoofField field(frame, f.building().look.sag, f.building().roof_shape);
        double worst = 0.0;
        for (int i = 0; i < 2000; ++i) {
            // A place a little in from the ends, on the slope to one eave, and straight out from it there.
            const double along = 0.35 + 0.3 * one(random), across = 0.06 + 0.3 * one(random);
            DVec3 on = frame.corner + frame.u * (frame.length * along) + frame.v * (frame.span * across);
            on.y = field.surface(on);
            const double n = std::sqrt(1.0 + frame.climb * frame.climb);
            const DVec3 out = (DVec3{0.0, 1.0, 0.0} - frame.v * frame.climb) * (1.0 / n);
            const double off = one(random) * 0.5 - 0.25;
            worst = std::max(worst, std::abs(field.covering(on + out * off) - field.roof(on)));
        }
        std::printf("%s: %.6f m apart at most\n", roof, worst);
        GIANT_CHECK(worst < 1e-6);
    }
}

GIANT_TEST("roof shape: a scene from before there were tiles keeps its roofs; a changed kit is bent anew; strokes leave no kits behind, damage or not") {
    Fixture f;
    f.house(8, 8, "gable");
    Json old = Json::parse(world::save_scene(f.state.scene));
    GIANT_CHECK(old["buildings"][0].value("roof_tiles", false));
    old["buildings"][0].erase("roof_tiles");
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(old.dump(), loaded));
    GIANT_CHECK(loaded.buildings.size() == 1 && !loaded.buildings[0].look.roof_tiles);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sag", 0.3}}).ok);
    const auto bent_roofs = [&] {
        std::vector<const world::Kit*> out;
        for (const world::Entity& e : f.state.scene.entities()) {
            // (A grey box's roof is laid with its floors.)
            if (const world::Kit* k = f.state.scene.find_kit(e.kit); k != nullptr && k->name.starts_with("grey box: floor") && made_for_a_roof(k->name)) out.push_back(k);
        }
        return out;
    };
    GIANT_CHECK(!bent_roofs().empty());
    for (world::Kit& k : f.state.scene.kits) {
        if (!k.name.starts_with("grey box: floor") || made_for_a_roof(k.name)) continue;
        k.strength = 4321.0f;
        for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::wood;
    }
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"again", true}}).ok);
    for (const world::Kit* k : bent_roofs()) GIANT_CHECK(k->strength == 4321.0f && k->pieces[0].material.surface == world::Surface::wood);
    // (Something else of the scene is damaged, as in any town that was played in.)
    const world::Entity other = f.state.scene.entities().front();
    world::CellDamage damage;
    world::KeptKit broken;
    broken.entity = other.id;
    broken.kit = other.kit;
    damage.kits.push_back(broken);
    f.state.scene.set_damage(world::cell_of(other.transform.position), damage);
    std::mt19937 random(6);
    usize first = 0;
    for (int i = 0; i < 12; ++i) {
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sculpt", dabs(f.building(), 8, 8, random, 2)}}).ok);
        if (i == 3) first = f.state.scene.kits.size();
    }
    std::printf("kits after 4 strokes %zu, after 12 %zu\n", first, f.state.scene.kits.size());
    GIANT_CHECK(f.state.scene.kits.size() < first + first / 2);
    GIANT_CHECK(f.state.scene.find_kit(other.kit) != nullptr);
}

GIANT_TEST("roof shape: many made meshes at once, on other threads, are those made one by one") {
    Fixture f;
    f.house(12, 8, "hip", 2);
    std::mt19937 random(9);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sag", 0.4}, {"sculpt", dabs(f.building(), 12, 8, random, 20)}}).ok);
    std::vector<std::string> paths;
    for (const world::Kit& k : f.state.scene.kits) {
        for (const world::KitPiece& p : k.pieces) {
            if (p.shape == world::Shape::mesh) paths.push_back(p.mesh);
        }
    }
    GIANT_CHECK(paths.size() > 200);
    paths.push_back("@box/0x1x1#bend=nonsense"); // (one that cannot be made is left out, no more)
    JobSystem jobs{4};
    MeshLibrary together{nullptr}, alone{nullptr};
    together.load_made_all(paths, &jobs);
    for (const std::string& path : paths) {
        const MeshLibrary::Mesh* const a = together.find(path);
        const MeshLibrary::Mesh* const b = alone.load_made(path).mesh;
        GIANT_CHECK((a == nullptr) == (b == nullptr));
        if (a == nullptr || b == nullptr) continue;
        GIANT_CHECK(a->triangles == b->triangles && a->clusters == b->clusters && a->box_min == b->box_min && a->box_max == b->box_max);
    }
    const usize had = together.meshes().size();
    together.load_made_all(paths, &jobs);
    GIANT_CHECK(together.meshes().size() == had);
}
