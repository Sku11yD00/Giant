// Building sets (world/building_set.h, building_commands.cpp): roles from file
// names, sets made from a folder with the module measured, the grey-box set,
// and pieces placed by role, fitted and shared.
#include "../src/audio_state.h"
#include "../src/break_effects.h"
#include "../src/building_commands.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/explosives.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/living_building.h"
#include "../src/mesh_library.h"
#include "../src/roof_shape.h"
#include "../src/scene_render.h"
#include "../src/viewport_pick.h"

#include "giant/core/text.h"
#include "giant/rhi/rhi.h"
#include "giant/render/renderer.h"
#include "gltf_test_files.h"
#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <string>
#include <tuple>
#include <utility>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using world::BuildingRole;

namespace {

namespace fs = std::filesystem;

Json at(double x, double y, double z) { return Json::array({x, y, z}); }

// A mesh file of boxes, each from lo to hi (12 triangles a box, one mesh).
void write_boxes(const fs::path& file, const std::vector<std::pair<Vec3, Vec3>>& boxes) {
    std::vector<float> p;
    std::vector<u16> idx;
    Vec3 low = boxes.front().first;
    Vec3 high = boxes.front().second;
    for (const auto& [lo, hi] : boxes) {
        const u16 first = static_cast<u16>(p.size() / 3);
        for (int i = 0; i < 8; ++i) {
            p.push_back((i & 1) ? hi.x : lo.x);
            p.push_back((i & 2) ? hi.y : lo.y);
            p.push_back((i & 4) ? hi.z : lo.z);
        }
        for (const int k : {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3}) {
            idx.push_back(static_cast<u16>(first + k));
        }
        low = {std::min(low.x, lo.x), std::min(low.y, lo.y), std::min(low.z, lo.z)};
        high = {std::max(high.x, hi.x), std::max(high.y, hi.y), std::max(high.z, hi.z)};
    }
    std::vector<u8> bin;
    geometry::testing::append(bin, p);
    geometry::testing::append(bin, idx);
    const usize points = p.size() * sizeof(float);
    const usize indices = idx.size() * sizeof(u16);
    char json[1024];
    std::snprintf(json, sizeof json,
                  R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":%zu}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu}],"accessors":[{"bufferView":0,"componentType":5126,"count":%zu,"type":"VEC3","min":[%g,%g,%g],"max":[%g,%g,%g]},{"bufferView":1,"componentType":5123,"count":%zu,"type":"SCALAR"}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})",
                  points + indices, points, points, indices, p.size() / 3, static_cast<double>(low.x), static_cast<double>(low.y),
                  static_cast<double>(low.z), static_cast<double>(high.x), static_cast<double>(high.y), static_cast<double>(high.z), idx.size());
    const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
}

// A mesh file of a piece's two faces with a picture mapped on them: a wall's (at lo.z and hi.z, the picture
// `repeat_u` metres wide along x and `repeat_v` high, its top at the wall's top) or, `flat`, a slab's (at lo.y and
// hi.y, the picture along x and z from the origin).
// `far_side`: 1 the far face (at hi) mapped mirrored and facing the other way, as a wall read from behind; 2 the
// picture not laid flat (one corner of each face pulled a third of a repeat along).
void write_mapped(const fs::path& file, Vec3 lo, Vec3 hi, bool flat, float repeat_u, float repeat_v, int far_side = 0) {
    std::vector<float> p, uv;
    std::vector<u16> idx;
    for (int face = 0; face < 2; ++face) {
        const u16 first = static_cast<u16>(p.size() / 3);
        for (int i = 0; i < 4; ++i) {
            const float x = (i & 1) ? hi.x : lo.x;
            const float other = (i & 2) ? (flat ? hi.z : hi.y) : (flat ? lo.z : lo.y);
            const float fixed = face == 0 ? (flat ? lo.y : lo.z) : (flat ? hi.y : hi.z);
            p.push_back(x);
            p.push_back(flat ? fixed : other);
            p.push_back(flat ? other : fixed);
            uv.push_back((far_side == 1 && face == 1 ? hi.x - x : x) / repeat_u + (far_side == 2 && i == 3 ? 0.37f : 0.0f));
            uv.push_back(flat ? other / repeat_v : (hi.y - other) / repeat_v);
        }
        if (far_side == 1 && face == 1) {
            for (const int k : {0, 3, 1, 0, 2, 3}) idx.push_back(static_cast<u16>(first + k));
        } else {
            for (const int k : {0, 1, 3, 0, 3, 2}) idx.push_back(static_cast<u16>(first + k));
        }
    }
    std::vector<u8> bin;
    geometry::testing::append(bin, p);
    geometry::testing::append(bin, uv);
    geometry::testing::append(bin, idx);
    const usize points = p.size() * sizeof(float), uvs = uv.size() * sizeof(float), indices = idx.size() * sizeof(u16);
    char json[1400];
    std::snprintf(json, sizeof json,
                  R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":%zu}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu}],"accessors":[{"bufferView":0,"componentType":5126,"count":8,"type":"VEC3","min":[%g,%g,%g],"max":[%g,%g,%g]},{"bufferView":1,"componentType":5126,"count":8,"type":"VEC2"},{"bufferView":2,"componentType":5123,"count":12,"type":"SCALAR"}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})",
                  points + uvs + indices, points, points, uvs, points + uvs, indices, static_cast<double>(lo.x), static_cast<double>(lo.y),
                  static_cast<double>(lo.z), static_cast<double>(hi.x), static_cast<double>(hi.y), static_cast<double>(hi.z));
    const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
}

// How far every corner of a kit's wedges is from the picture `u_of` and `v_of` lay over the kit's plane (its x
// and, `flat`, z, else y), in repeats, the worst; and whether all its wedges map their picture and stand unscaled.
struct Mapped {
    double worst = 0.0;
    usize wedges = 0, mapped = 0, scaled = 0;
};
template <typename U, typename V>
Mapped mapped_by(const world::Kit& kit, bool flat, const U& u_of, const V& v_of) {
    Mapped out;
    for (const world::KitPiece& p : kit.pieces) {
        const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
        if (!wedge) continue;
        ++out.wedges;
        out.mapped += wedge->mapped ? usize{1} : usize{0};
        out.scaled += p.transform.scale == Vec3{1.0f, 1.0f, 1.0f} ? usize{0} : usize{1};
        const std::optional<geometry::ImportResult> made = MeshLibrary::made_import(p.mesh);
        if (!made) continue;
        for (const geometry::Vertex& v : made->mesh.vertices) {
            const Vec3 at = rotate(p.transform.rotation, Vec3{v.position.x * p.transform.scale.x, v.position.y * p.transform.scale.y, v.position.z * p.transform.scale.z});
            const double x = p.transform.position.x + static_cast<double>(at.x);
            const double y = flat ? p.transform.position.z + static_cast<double>(at.z) : p.transform.position.y + static_cast<double>(at.y);
            const double du = static_cast<double>(v.uv.u) - u_of(x, y), dv = static_cast<double>(v.uv.v) - v_of(x, y);
            out.worst = std::max({out.worst, std::abs(du - std::round(du)), std::abs(dv - std::round(dv))});
        }
    }
    return out;
}

// A built piece's wedges against the picture a piece from a file beside it shows: every corner of `made`'s wedges,
// where it stands in the world, as `beside` counts it in its own frame (x and, `flat`, z, else y: the frame its
// file's picture was fitted in), off from `u_of` and `v_of` there by this much of a repeat at most.
template <typename U, typename V>
double off_beside(const world::Scene& scene, const world::Entity& made, const world::Entity& beside, bool flat, const U& u_of, const V& v_of, bool from_first = false) {
    double worst = 0.0;
    std::optional<std::pair<double, double>> first;
    for (const world::KitPiece& p : scene.find_kit(made.kit)->pieces) {
        const std::optional<geometry::ImportResult> mesh = MeshLibrary::made_import(p.mesh);
        if (!mesh || (!MeshLibrary::wedge_size(p.mesh) && !MeshLibrary::stretched_name(p.mesh))) continue;
        for (const geometry::Vertex& v : mesh->mesh.vertices) {
            // (Of a slab or a wall: the corners of its pictured faces, which look along the kit's plane's normal.)
            const Vec3 looks = rotate(p.transform.rotation, v.normal);
            if (MeshLibrary::stretched_name(p.mesh) && std::abs(flat ? looks.y : looks.z) < 0.9f) continue;
            const Vec3 in_kit = rotate(p.transform.rotation, Vec3{v.position.x * p.transform.scale.x, v.position.y * p.transform.scale.y, v.position.z * p.transform.scale.z});
            const Vec3 turned = rotate(made.transform.rotation, Vec3{static_cast<float>(p.transform.position.x) + in_kit.x, static_cast<float>(p.transform.position.y) + in_kit.y,
                                                                    static_cast<float>(p.transform.position.z) + in_kit.z});
            const DVec3 world_at = made.transform.position + DVec3{turned.x, turned.y, turned.z};
            const DVec3 from = world_at - beside.transform.position;
            const Vec3 there = rotate(conjugate(beside.transform.rotation), Vec3{static_cast<float>(from.x), static_cast<float>(from.y), static_cast<float>(from.z)});
            const double x = static_cast<double>(there.x), y = static_cast<double>(flat ? there.z : there.y);
            double du = static_cast<double>(v.uv.u) - u_of(x, y), dv = static_cast<double>(v.uv.v) - v_of(x, y);
            // (`from_first`: the picture's size alone, wherever it starts.)
            if (!first) first = {du, dv};
            if (from_first) du -= first->first, dv -= first->second;
            worst = std::max({worst, std::abs(du - std::round(du)), std::abs(dv - std::round(dv))});
        }
    }
    return worst;
}
// Where `e` stands as `beside` counts it.
Vec3 seen_from(const world::Entity& e, const world::Entity& beside) {
    const DVec3 from = e.transform.position - beside.transform.position;
    return rotate(conjugate(beside.transform.rotation), Vec3{static_cast<float>(from.x), static_cast<float>(from.y), static_cast<float>(from.z)});
}

// A box mesh file from lo to hi (12 triangles).
void write_box(const fs::path& file, Vec3 lo, Vec3 hi) { write_boxes(file, {{lo, hi}}); }

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    fs::path folder;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_building_commands(commands, state);
        folder = fs::temp_directory_path() / ("giant_building_sets_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(folder);
    }
    ~Fixture() {
        std::error_code e;
        fs::remove_all(folder, e);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    std::string file(const char* name) const { return path_to_utf8(folder / name); }
};

// With physics, to break what is built: a ground plane, a set "art" of a wall, a wall round a window
// (a 1.2 m hole from 0.9 to 2.1 m up), a wall round a doorway (1.2 m wide, 2.1 m high) and a floor.
struct BreakFixture : Fixture {
    PhysicsState physics;
    PlayState play{physics};
    EffectsState effects;
    AudioState audio;
    BreakEffects breaking;
    Explosives explosives;
    BreakFixture() {
        state.physics = &physics;
        state.play = &play;
        state.effects = &effects;
        state.audio = &audio;
        state.break_effects = &breaking;
        state.explosives = &explosives;
        register_physics_commands(commands, state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}}).ok);
        const float a = -0.1f, b = 0.1f;
        write_boxes(folder / "Wall.glb", {{{0, 0, a}, {4, 3, b}}});
        write_boxes(folder / "Wall_Window.glb", {{{0, 0, a}, {4, 0.9f, b}}, {{0, 2.1f, a}, {4, 3, b}}, {{0, 0.9f, a}, {1.4f, 2.1f, b}}, {{2.6f, 0.9f, a}, {4, 2.1f, b}}});
        write_boxes(folder / "Wall_Door.glb", {{{0, 2.1f, a}, {4, 3, b}}, {{0, 0, a}, {1.4f, 2.1f, b}}, {{2.6f, 0, a}, {4, 2.1f, b}}});
        write_boxes(folder / "Floor.glb", {{{0, -0.2f, 0}, {4, 0, 4}}});
        GIANT_CHECK(run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(folder)}}).ok);
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            (void)run("step_physics", {{"seconds", 1.0 / 60.0}});
            effects.update(state.scene, state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
            breaking.update(state, 1.0 / 60.0);
            (void)effects.take();
        }
    }
    usize down(world::EntityId id) {
        const auto it = physics.piece_poses().find(id);
        return it == physics.piece_poses().end() ? 0 : it->second.size();
    }
    // What a charge thrown from `from` along +z sticks to (0: nothing in 10 m).
    world::EntityId hit(const DVec3& from) {
        const ai::CommandResult r = run("plant_explosive", {{"origin", {from.x, from.y, from.z}}, {"direction", {0, 0, 1}}, {"reach", 10.0}, {"kilograms", 0.01}, {"fuse", 1000.0}});
        if (!r.ok) return 0;
        const world::EntityId on = r.value.value("on", world::EntityId{0});
        (void)run("detonate", {{"ids", {r.value["id"]}}, {"disarm", true}});
        return on;
    }
};

} // namespace

GIANT_TEST("building pieces break: a mesh window and door are solid round their holes and open through them") {
    BreakFixture f;
    const ai::CommandResult r = f.run("place_building_pieces", {{"set", "art"},
                                                                {"pieces", {{{"role", "wall"}, {"at", at(0, 0, 0)}},
                                                                            {{"role", "window"}, {"at", at(10, 0, 0)}},
                                                                            {{"role", "door"}, {"at", at(20, 0, 0)}}}}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    const world::EntityId wall = r.value["ids"][0].get<world::EntityId>();
    const world::EntityId window = r.value["ids"][1].get<world::EntityId>();
    const world::EntityId door = r.value["ids"][2].get<world::EntityId>();
    for (const world::EntityId id : {wall, window, door}) {
        const world::Kit* k = f.state.scene.find_kit(f.state.scene.find(id)->kit);
        GIANT_CHECK(k != nullptr && k->breakable && k->pieces.size() >= 3 && k->pieces[0].whole);
        std::printf("  %s: %zu pieces\n", k != nullptr ? k->name.c_str() : "?", k != nullptr ? k->pieces.size() - 1 : 0);
    }
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frames(5);
    // Through the middle of each, 1.5 m up: the wall stops it; the window's and the doorway's holes do not.
    GIANT_CHECK(f.hit({2.0, 1.5, -3.0}) == wall);
    GIANT_CHECK(f.hit({12.0, 1.5, -3.0}) == 0);
    GIANT_CHECK(f.hit({22.0, 1.0, -3.0}) == 0);
    // Their walls round the holes do: the sill, the head, each side.
    GIANT_CHECK(f.hit({12.0, 0.4, -3.0}) == window);
    GIANT_CHECK(f.hit({12.0, 2.6, -3.0}) == window);
    GIANT_CHECK(f.hit({10.6, 1.5, -3.0}) == window);
    GIANT_CHECK(f.hit({13.4, 1.5, -3.0}) == window);
    GIANT_CHECK(f.hit({22.0, 2.6, -3.0}) == door);
    GIANT_CHECK(f.hit({20.6, 1.0, -3.0}) == door);
    // A blast at the window breaks it in its own pieces; the wall 6 m off stands.
    GIANT_CHECK(f.run("explode", {{"position", {12.0, 1.5, -0.6}}, {"kilograms", 5}}).ok);
    f.frames(240);
    std::printf("  window pieces down: %zu, wall: %zu\n", f.down(window), f.down(wall));
    GIANT_CHECK(f.down(window) >= 2 && f.down(wall) == 0);
}

GIANT_TEST("building pieces break: a house of mesh pieces is cut once a file, shares its kits, and comes down by its pieces") {
    BreakFixture f;
    const auto began = std::chrono::steady_clock::now();
    const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", {at(40, 0, 0), at(52, 0, 0), at(52, 0, 8), at(40, 0, 8)}}, {"storeys", 3}, {"roof", "flat"}});
    const double first = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    const usize kits = f.state.scene.kits.size();
    const auto again_began = std::chrono::steady_clock::now();
    GIANT_CHECK(f.run("build_building", {{"set", "art"}, {"points", {at(140, 0, 0), at(152, 0, 0), at(152, 0, 8), at(140, 0, 8)}}, {"storeys", 3}, {"roof", "flat"}}).ok);
    const double second = std::chrono::duration<double>(std::chrono::steady_clock::now() - again_began).count();
    std::printf("  a house of %zu mesh pieces: %.2f s with its %zu files cut, %.2f s again\n", r.value["ids"].size(), first, r.value["kits_made"].size(), second);
    GIANT_CHECK(f.state.scene.kits.size() == kits); // (the second house's kits are the first's)
    usize cut = 0;
    for (const world::Kit& k : f.state.scene.kits) cut += k.pieces.size() > 1 && k.pieces[0].whole ? usize{1} : usize{0};
    GIANT_CHECK(cut >= 4);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frames(10);
    GIANT_CHECK(f.run("explode", {{"position", {46.0, 1.0, 4.0}}, {"kilograms", 40}}).ok);
    f.frames(360);
    usize broken = 0, loose = 0;
    for (const Json& id : r.value["ids"]) {
        const usize d = f.down(id.get<world::EntityId>());
        broken += d > 0 ? usize{1} : usize{0};
        loose += d;
    }
    std::printf("  a 40 kg charge inside: %zu of %zu placements broken, %zu pieces loose\n", broken, r.value["ids"].size(), loose);
    GIANT_CHECK(broken >= 4 && loose >= 20);
    const auto poses = f.physics.piece_poses();
    for (const auto& [id, list] : poses) {
        for (const sim::PiecePose& pose : list) {
            GIANT_CHECK(std::isfinite(pose.at.position.x) && std::isfinite(pose.at.position.y) && std::isfinite(pose.at.position.z));
            GIANT_CHECK(pose.at.position.y > -2.0);
        }
    }
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
}

GIANT_TEST("building pieces break: a piece's file exported anew is cut again where it stood, turned and cut short as it was") {
    BreakFixture f;
    // A wall made along z: fitted with a quarter turn. One whole, one cut to half its length.
    fs::create_directories(f.folder / "side");
    write_boxes(f.folder / "side" / "Wall_Side.glb", {{{-0.1f, 0, 0}, {0.1f, 3, 4}}});
    GIANT_CHECK(f.run("make_building_set", {{"fill", false}, {"name", "side"}, {"files", {f.file("side/Wall_Side.glb")}}, {"width", 4}, {"height", 3}, {"thickness", 0.2}}).ok);
    const ai::CommandResult r = f.run("build_walls", {{"set", "side"}, {"points", {at(0, 0, 50), at(6, 0, 50)}}, {"corners", false}});
    if (!r.ok) std::printf("  build_walls: %s\n", r.error.c_str());
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    const auto kits_now = [&] {
        std::vector<world::Kit> out;
        for (const world::Kit& k : f.state.scene.kits) {
            if (k.name.starts_with("side: ")) out.push_back(k);
        }
        return out;
    };
    const std::vector<world::Kit> before = kits_now();
    GIANT_CHECK(before.size() == 2);
    for (const world::Kit& k : before) {
        GIANT_CHECK(k.pieces.size() >= 3 && !(k.pieces[0].transform.rotation == Quat{}));
        for (const world::KitPiece& p : k.pieces) GIANT_CHECK(p.transform.rotation == k.pieces[0].transform.rotation && p.transform.scale == k.pieces[0].transform.scale);
    }
    const std::string scene = f.file("kept.giantscene");
    GIANT_CHECK(f.run("save_scene", {{"path", scene}}).ok);
    // Unchanged, loaded: nothing is cut again, the kits are as they were.
    {
        const ai::CommandResult same = f.run("load_scene", {{"path", scene}});
        GIANT_CHECK(same.ok && !same.value.contains("kits_cut_again"));
        const std::vector<world::Kit> kept = kits_now();
        GIANT_CHECK(kept.size() == 2 && kept[0] == before[0] && kept[1] == before[1]);
    }
    // Exported anew, a little taller.
    write_boxes(f.folder / "side" / "Wall_Side.glb", {{{-0.1f, 0, 0}, {0.1f, 3.2f, 4}}});
    const ai::CommandResult loaded = f.run("load_scene", {{"path", scene}});
    GIANT_CHECK(loaded.ok);
    GIANT_CHECK(loaded.ok && loaded.value.contains("kits_cut_again") && loaded.value["kits_cut_again"].size() == 2);
    const std::vector<world::Kit> after = kits_now();
    GIANT_CHECK(after.size() == 2);
    for (usize i = 0; i < after.size() && i < before.size(); ++i) {
        const world::Kit& k = after[i];
        GIANT_CHECK(k.pieces.size() >= 3 && k.pieces[0].whole);
        GIANT_CHECK(k.pieces[0].transform == before[i].pieces[0].transform);
        double far_along = 0.0;
        const double length = k.name.find(" cut ") != std::string::npos ? 2.0 : 4.0;
        for (const world::KitPiece& p : k.pieces) {
            GIANT_CHECK(p.transform.rotation == k.pieces[0].transform.rotation && p.transform.scale == k.pieces[0].transform.scale);
            // (Along the wall's run, x, within its length; not out along z as the file lies.)
            GIANT_CHECK(std::abs(p.transform.position.z) < 0.11);
            if (p.whole) continue;
            GIANT_CHECK(p.transform.position.x > 0.0 && p.transform.position.x < length);
            far_along = std::max(far_along, p.transform.position.x);
        }
        GIANT_CHECK(far_along > length * 0.6);
    }
    // Solid as it stands: the whole wall over its 4 m, the cut one over its 2 m and no further.
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frames(5);
    const world::EntityId whole_wall = r.value["ids"][0].get<world::EntityId>();
    const world::EntityId short_wall = r.value["ids"][1].get<world::EntityId>();
    GIANT_CHECK(f.hit({3.5, 1.5, 47.0}) == whole_wall);
    GIANT_CHECK(f.hit({4.5, 1.5, 47.0}) == short_wall);
    GIANT_CHECK(f.hit({5.7, 1.5, 47.0}) == short_wall);
    GIANT_CHECK(f.hit({6.3, 1.5, 47.0}) == 0);
    GIANT_CHECK(f.hit({5.0, 3.1, 47.0}) == short_wall); // (taller now)
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    // Another wall cut to the same length shares the kit cut again (its places differ in the last bit).
    GIANT_CHECK(f.run("build_walls", {{"set", "side"}, {"points", {at(0, 0, 60), at(6, 0, 60)}}, {"corners", false}}).ok);
    GIANT_CHECK(f.run("build_walls", {{"set", "side"}, {"points", {at(0, 0, 70), at(7, 0, 70)}}, {"corners", false}}).ok);
    GIANT_CHECK(f.run("save_scene", {{"path", scene}}).ok);
    write_boxes(f.folder / "side" / "Wall_Side.glb", {{{-0.1f, 0, 0}, {0.1f, 3.3f, 4}}});
    GIANT_CHECK(f.run("load_scene", {{"path", scene}}).ok);
    GIANT_CHECK(f.run("build_walls", {{"set", "side"}, {"points", {at(0, 0, 80), at(7, 0, 80)}}, {"corners", false}}).ok);
    GIANT_CHECK(kits_now().size() == 3);
}

GIANT_TEST("building sets: roles are guessed from file names, the most telling word winning") {
    using world::role_from_file_name;
    GIANT_CHECK(role_from_file_name("SM_Wall_01.glb") == BuildingRole::wall);
    GIANT_CHECK(role_from_file_name("SM_Wall_Window_01.fbx") == BuildingRole::window);
    GIANT_CHECK(role_from_file_name("WallDoorway.glb") == BuildingRole::door);
    GIANT_CHECK(role_from_file_name("InnerCorner.glb") == BuildingRole::inner_corner);
    GIANT_CHECK(role_from_file_name("corner-outer.glb") == BuildingRole::corner);
    GIANT_CHECK(role_from_file_name("Floor_Tile_4x4.glb") == BuildingRole::floor);
    GIANT_CHECK(role_from_file_name("foundation.gltf") == BuildingRole::floor);
    GIANT_CHECK(role_from_file_name("Roof_Edge_A.glb") == BuildingRole::roof_edge);
    GIANT_CHECK(role_from_file_name("SM_Gutter_A.glb") == BuildingRole::roof_edge);
    for (const char* edge : {"SM_Roof_Gutter_01.glb", "Roof_Fascia.glb", "RoofGutter.fbx", "Facia_Board.glb", "Fascias.glb", "Gutter_Corner.glb"}) {
        GIANT_CHECK(role_from_file_name(edge) == BuildingRole::roof_edge);
    }
    for (const char* street : {"Curb_Gutter.glb", "Street_Gutter_Straight.glb"}) GIANT_CHECK(!role_from_file_name(street).has_value());
    GIANT_CHECK(role_from_file_name("Eaves_Window.glb") == BuildingRole::window);
    GIANT_CHECK(role_from_file_name("Door_Fascia.glb") == BuildingRole::door);
    GIANT_CHECK(role_from_file_name("Fascia_Board.fbx") == BuildingRole::roof_edge);
    GIANT_CHECK(role_from_file_name("Wall_Eaves.glb") == BuildingRole::wall);
    GIANT_CHECK(role_from_file_name("RoofRidge.glb") == BuildingRole::roof_ridge);
    GIANT_CHECK(role_from_file_name("roof_02.glb") == BuildingRole::roof);
    GIANT_CHECK(role_from_file_name("Wall_Half.glb") == BuildingRole::half_wall);
    GIANT_CHECK(role_from_file_name("Stairs_Wood.glb") == BuildingRole::stairs);
    GIANT_CHECK(role_from_file_name("Column2.glb") == BuildingRole::pillar);
    GIANT_CHECK(role_from_file_name("gable_end.glb") == BuildingRole::gable);
    GIANT_CHECK(role_from_file_name("Roof_Hip_A.glb") == BuildingRole::roof); // (roof_hip is set by hand)
    GIANT_CHECK(!role_from_file_name("barrel.glb"));
    // Common pack names (Unreal, Synty, Kenney kits).
    GIANT_CHECK(role_from_file_name("SM_Wall_Corner_01.fbx") == BuildingRole::corner);
    GIANT_CHECK(role_from_file_name("Foundation_Wall.fbx") == BuildingRole::wall);
    GIANT_CHECK(role_from_file_name("Floor_Corner.fbx") == BuildingRole::floor);
    GIANT_CHECK(role_from_file_name("Ceiling_Corner.fbx") == BuildingRole::ceiling);
    GIANT_CHECK(role_from_file_name("Stair_Railing.fbx") == BuildingRole::trim);
    GIANT_CHECK(role_from_file_name("Roof_Corner.fbx") == BuildingRole::roof_edge);
    GIANT_CHECK(role_from_file_name("Wall_Tile.fbx") == BuildingRole::wall);
    GIANT_CHECK(role_from_file_name("SMWallWindow.fbx") == BuildingRole::window);
    GIANT_CHECK(role_from_file_name("Wall_Door_Frame.fbx") == BuildingRole::door);
    GIANT_CHECK(role_from_file_name("WindowFrame.fbx") == BuildingRole::window);
    GIANT_CHECK(role_from_file_name("Pillar_Base.fbx") == BuildingRole::pillar);
    GIANT_CHECK(role_from_file_name("WALLs.fbx") == BuildingRole::wall);
    GIANT_CHECK(role_from_file_name("SM_DOORs.fbx") == BuildingRole::door);
    GIANT_CHECK(role_from_file_name("Ceiling_Window.fbx") == BuildingRole::window); // a skylight
    GIANT_CHECK(role_from_file_name("Wall_Rail.fbx") == BuildingRole::wall);
    for (usize r = 0; r < world::k_building_role_count; ++r) {
        const auto role = static_cast<BuildingRole>(r);
        GIANT_CHECK(world::building_role_from_string(world::to_string(role)) == role);
    }
}

GIANT_TEST("building sets: a set from a folder sorts its files, measures the module from its walls, and is undoable") {
    Fixture f;
    // Walls made along z (as many packs are), 4 m by 3 m by 0.25 m; one odd short one.
    write_box(f.folder / "SM_Wall_A.glb", {-0.125f, 0, -2}, {0.125f, 3, 2});
    write_box(f.folder / "SM_Wall_B.glb", {-0.125f, 0, -2}, {0.125f, 3, 2});
    write_box(f.folder / "SM_Wall_Window.glb", {-0.125f, 0, -2}, {0.125f, 3, 2});
    write_box(f.folder / "SM_Wall_Stub.glb", {-0.125f, 0, -0.5f}, {0.125f, 1, 0.5f});
    write_box(f.folder / "SM_Floor.glb", {-2, -0.2f, -2}, {2, 0, 2});
    write_box(f.folder / "SM_Corner.glb", {-0.125f, 0, -0.125f}, {0.125f, 3, 0.125f});
    write_box(f.folder / "Barrel.glb", {0, 0, 0}, {1, 1, 1});
    const ai::CommandResult r = f.run("make_building_set", {{"fill", false}, {"name", "town"}, {"folder", path_to_utf8(f.folder)}});
    GIANT_CHECK(r.ok);
    // (The stub, a wall by its name and a quarter of the module wide, is left out and said.)
    GIANT_CHECK((r.value["pieces"].size()) == (usize{5}));
    GIANT_CHECK((r.value["unsorted"].size()) == (usize{1}));
    GIANT_CHECK(r.value["misfits"].size() == usize{1} && r.value["misfits"][0]["file"].get<std::string>().find("Stub") != std::string::npos);
    GIANT_CHECK((r.value["roles"]["wall"].get<usize>()) == (usize{2}));
    GIANT_CHECK_NEAR(r.value["width"].get<double>(), 4.0, 1e-4);
    GIANT_CHECK_NEAR(r.value["height"].get<double>(), 3.0, 1e-4);
    GIANT_CHECK_NEAR(r.value["thickness"].get<double>(), 0.25, 1e-4);
    GIANT_CHECK((f.state.scene.building_sets.size()) == (usize{1}));
    // A role by hand; a name not among them refused; the same name again refused without replace.
    GIANT_CHECK(!f.run("make_building_set", {{"name", "town"}, {"folder", path_to_utf8(f.folder)}}).ok);
    GIANT_CHECK(!f.run("make_building_set", {{"name", "b"}, {"folder", path_to_utf8(f.folder)}, {"roles", {{"nope.glb", "wall"}}}}).ok);
    const ai::CommandResult by_hand =
        f.run("make_building_set", {{"fill", false}, {"name", "town"}, {"folder", path_to_utf8(f.folder)}, {"roles", {{"Barrel.glb", "pillar"}}}, {"replace", true}});
    GIANT_CHECK(by_hand.ok);
    GIANT_CHECK((by_hand.value["roles"]["pillar"].get<usize>()) == (usize{1}));
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.building_sets.empty());
    GIANT_CHECK(!f.run("make_building_set", {{"name", "x"}, {"folder", path_to_utf8(f.folder / "missing")}}).ok);
}

GIANT_TEST("building sets: mesh pieces are fitted to their role: walls from their place along x, floors under it, posts on it") {
    // A wall made along z with its origin in its middle: turned to run along x from the origin.
    const world::Transform wall = fit_building_piece(BuildingRole::wall, {-0.1f, 0, -2}, {0.1f, 3, 2});
    const WorldBox w = world_box(wall.position, wall.rotation, wall.scale, {-0.1f, 0, -2}, {0.1f, 3, 2});
    GIANT_CHECK_NEAR(w.lo.x, 0.0, 1e-5);
    GIANT_CHECK_NEAR(w.hi.x, 4.0, 1e-5);
    GIANT_CHECK_NEAR(w.lo.y, 0.0, 1e-5);
    GIANT_CHECK_NEAR(w.lo.z, -0.1, 1e-5);
    GIANT_CHECK_NEAR(w.hi.z, 0.1, 1e-5);
    const world::Transform floor = fit_building_piece(BuildingRole::floor, {-2, -0.3f, -2}, {2, 0.1f, 2});
    const WorldBox fl = world_box(floor.position, floor.rotation, floor.scale, {-2, -0.3f, -2}, {2, 0.1f, 2});
    GIANT_CHECK_NEAR(fl.lo.x, 0.0, 1e-5);
    GIANT_CHECK_NEAR(fl.lo.z, 0.0, 1e-5);
    GIANT_CHECK_NEAR(fl.hi.y, 0.0, 1e-5);
    const world::Transform post = fit_building_piece(BuildingRole::corner, {1, 2, 1}, {1.2f, 5, 1.2f});
    const WorldBox p = world_box(post.position, post.rotation, post.scale, {1, 2, 1}, {1.2f, 5, 1.2f});
    GIANT_CHECK_NEAR(p.lo.x + p.hi.x, 0.0, 1e-5);
    GIANT_CHECK_NEAR(p.lo.y, 0.0, 1e-5);
    GIANT_CHECK_NEAR(p.lo.z + p.hi.z, 0.0, 1e-5);
}

GIANT_TEST("building sets: the grey-box set's walls are blocks with real holes, its floor lies under its place") {
    const auto kits = grey_box_kits("g", 4, 3, 0.2);
    GIANT_CHECK(!kits.empty());
    for (const auto& [role, kit] : kits) {
        GIANT_CHECK(kit.breakable);
        GIANT_CHECK(!kit.pieces.empty());
        // Every block a metre or so, none over 1.5 m on a side (so a wall breaks in blocks); a step is a column.
        // Where there are whole boxes, every block lies inside one (so nothing shows before it breaks).
        for (const world::KitPiece& piece : kit.pieces) {
            if (role == BuildingRole::stairs || piece.whole) continue;
            GIANT_CHECK(piece.transform.scale.x <= 1.5f && piece.transform.scale.y <= 1.5f);
        }
        const auto box = [&](const world::KitPiece& piece) {
            return world_box(piece.transform.position, piece.transform.rotation, piece.transform.scale, {-0.5f, -0.5f, -0.5f},
                             {0.5f, 0.5f, 0.5f});
        };
        if (role == BuildingRole::window || role == BuildingRole::door) {
            // Nothing covers the hole's middle: 2 m along, 1.5 m (window) or 1 m (door) up.
            const double y = role == BuildingRole::window ? 1.5 : 1.0;
            for (const world::KitPiece& piece : kit.pieces) {
                const WorldBox b = box(piece);
                GIANT_CHECK(!(b.lo.x < 2.0 && b.hi.x > 2.0 && b.lo.y < y && b.hi.y > y));
            }
        }
        if (role == BuildingRole::wall) {
            double area = 0;
            double whole_area = 0;
            for (const world::KitPiece& piece : kit.pieces) {
                if (piece.whole) {
                    const WorldBox b = box(piece);
                    whole_area += (b.hi.x - b.lo.x) * (b.hi.y - b.lo.y);
                    continue;
                }
                const WorldBox b = box(piece);
                area += (b.hi.x - b.lo.x) * (b.hi.y - b.lo.y);
                GIANT_CHECK(b.lo.x > -1e-9 && b.hi.x < 4 + 1e-9 && b.lo.y > -1e-9 && b.hi.y < 3 + 1e-9);
            }
            GIANT_CHECK_NEAR(area, 12.0, 1e-6); // the whole wall, no gaps and no overlaps
            GIANT_CHECK_NEAR(whole_area, 12.0, 1e-6);
        }
        if (role == BuildingRole::floor) {
            for (const world::KitPiece& piece : kit.pieces) GIANT_CHECK(box(piece).hi.y < 1e-9);
        }
    }
}

GIANT_TEST("building sets: placed pieces share one kit a file, walls meet end to end, variants stay put, undo takes all") {
    Fixture f;
    write_box(f.folder / "Wall_A.glb", {-0.1f, 0, -2}, {0.1f, 3, 2});
    write_box(f.folder / "Wall_B.glb", {-0.1f, 0, -2}, {0.1f, 3, 2});
    write_box(f.folder / "Window.glb", {-2, 0, -0.1f}, {2, 3, 0.1f});
    write_box(f.folder / "Corner.glb", {-0.1f, 0, -0.1f}, {0.1f, 3, 0.1f});
    GIANT_CHECK(f.run("make_building_set", {{"fill", false}, {"name", "t"}, {"folder", path_to_utf8(f.folder)}}).ok);
    Json pieces = Json::array();
    for (int i = 0; i < 8; ++i) pieces.push_back({{"role", "wall"}, {"at", at(4.0 * i, 0, 0)}});
    pieces.push_back({{"role", "window"}, {"at", at(0, 0, 0)}, {"yaw", 90}});
    pieces.push_back({{"role", "corner"}, {"at", at(0, 0, 0)}});
    const ai::CommandResult r = f.run("place_building_pieces", {{"set", "t"}, {"pieces", pieces}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK((r.value["ids"].size()) == (usize{10}));
    GIANT_CHECK((r.value["kits_made"].size()) == (usize{4})); // both wall variants were picked over 8 places
    for (const world::Kit& k : f.state.scene.kits) {
        GIANT_CHECK(k.breakable);
        // Cut to break: the file whole first (drawn until it breaks), then its pieces, each solid by its own shape.
        GIANT_CHECK(k.pieces.size() >= 3 && k.pieces[0].whole && k.pieces[0].hull.empty());
        for (usize i = 1; i < k.pieces.size(); ++i) GIANT_CHECK(!k.pieces[i].whole && k.pieces[i].hull.size() >= 4);
    }
    // Walls end to end: each one's box from its place 4 m along x.
    KitBoxes boxes;
    for (int i = 0; i < 8; ++i) {
        const world::Entity& e = *f.state.scene.find(r.value["ids"][static_cast<usize>(i)].get<world::EntityId>());
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        GIANT_CHECK_NEAR(b->lo.x, 4.0 * i, 1e-4);
        GIANT_CHECK_NEAR(b->hi.x, 4.0 * i + 4.0, 1e-4);
        GIANT_CHECK_NEAR(b->lo.z, -0.1, 1e-4);
    }
    // Yaw 90 runs along -z.
    const world::Entity& window = *f.state.scene.find(r.value["ids"][8].get<world::EntityId>());
    const std::optional<WorldBox> wb = entity_box(f.state.scene, &f.meshes, window, &boxes);
    GIANT_CHECK_NEAR(wb->lo.z, -4.0, 1e-4);
    GIANT_CHECK_NEAR(wb->hi.z, 0.0, 1e-4);
    // The same places pick the same variants again; another kit is not made.
    const ai::CommandResult again = f.run("place_building_pieces", {{"set", "t"}, {"pieces", pieces}});
    GIANT_CHECK(again.ok);
    GIANT_CHECK(again.value["kits_made"].empty());
    for (usize i = 0; i < 8; ++i) {
        GIANT_CHECK((f.state.scene.find(again.value["ids"][i].get<world::EntityId>())->kit) == (f.state.scene.find(r.value["ids"][i].get<world::EntityId>())->kit));
    }
    // Refused: a role the set lacks, a variant past its pieces.
    GIANT_CHECK(!f.run("place_building_pieces", {{"set", "t"}, {"pieces", {{{"role", "stairs"}, {"at", at(0, 0, 0)}}}}}).ok);
    GIANT_CHECK(!f.run("place_building_pieces", {{"set", "t"}, {"pieces", {{{"role", "wall"}, {"at", at(0, 0, 0)}, {"variant", 2}}}}}).ok);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.kits.empty());
    GIANT_CHECK(f.state.scene.entities().empty());
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK((f.state.scene.kits.size()) == (usize{4}));
    GIANT_CHECK((f.state.scene.entities().size()) == (usize{10}));
}

GIANT_TEST("building sets: the grey-box set is made and placed, edited, listed, removed, and kept in the scene's text") {
    Fixture f;
    const ai::CommandResult g = f.run("make_grey_box_set");
    GIANT_CHECK(g.ok);
    GIANT_CHECK((g.value["name"].get<std::string>()) == (std::string("grey box")));
    GIANT_CHECK(f.state.scene.find_kit("grey box: window") != nullptr);
    GIANT_CHECK(f.run("place_building_pieces", {{"set", "grey box"},
                                                {"pieces", {{{"role", "door"}, {"at", at(0, 0, 0)}}, {{"role", "floor"}, {"at", at(0, 0, 0)}}}}})
                    .ok);
    GIANT_CHECK(f.run("set_building_set", {{"name", "grey box"}, {"breakable", false}}).ok);
    GIANT_CHECK(!f.run("set_building_set", {{"name", "grey box"}, {"pieces", {{{"role", "wall"}}}}}).ok); // no mesh or kit
    const ai::CommandResult listed = f.run("get_building_sets");
    GIANT_CHECK(!listed.value["sets"][0]["breakable"].get<bool>());
    // Saved and read back the same.
    const std::string text = world::save_scene(f.state.scene);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(text, back).has_value());
    GIANT_CHECK(back.building_sets == f.state.scene.building_sets);
    GIANT_CHECK(f.run("remove_building_set", {{"name", "grey box"}}).ok);
    GIANT_CHECK(f.state.scene.building_sets.empty());
    GIANT_CHECK(f.state.scene.find_kit("grey box: wall") != nullptr); // its kits stay
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK((f.state.scene.building_sets.size()) == (usize{1}));
}

GIANT_TEST("building sets stress: a 20,000-piece street in one step stays quick, shares the set's 10 kits, and undoes whole") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const char* roles[] = {"wall", "window", "door", "wall"};
    Json pieces = Json::array();
    for (int i = 0; i < 20000; ++i) {
        const int house = i / 40;
        const int k = i % 40;
        pieces.push_back({{"role", roles[k % 4]}, {"at", at(house * 20.0 + (k % 4) * 4.0, (k / 4) * 3.0, (house % 7) * 30.0)}, {"yaw", (k % 2) * 90}});
    }
    const auto t0 = std::chrono::steady_clock::now();
    const ai::CommandResult r = f.run("place_building_pieces", {{"set", "grey box"}, {"pieces", pieces}});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("    20,000 pieces placed in %.0f ms\n", ms);
    GIANT_CHECK(r.ok);
    GIANT_CHECK((r.value["ids"].size()) == (usize{20000}));
    GIANT_CHECK((f.state.scene.kits.size()) == (usize{10}));
    GIANT_CHECK(ms < 10000.0);
    const auto t1 = std::chrono::steady_clock::now();
    GIANT_CHECK(f.commands.undo());
    std::printf("    undone in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
    GIANT_CHECK(f.state.scene.entities().empty());
    GIANT_CHECK((f.state.scene.kits.size()) == (usize{10})); // (the set's kits came with the set)
}

GIANT_TEST("building sets: kits are told apart by file, fit and breaking, however long the set's name") {
    Fixture f;
    // A long name: every grey-box kit still its own (cut from the set's name, not the role).
    const std::string long_name(127, 'n');
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", long_name}}).ok);
    GIANT_CHECK(f.state.scene.kits.size() == usize{10});
    for (const world::Kit& k : f.state.scene.kits) GIANT_CHECK(k.name.size() <= world::k_max_name_bytes);
    GIANT_CHECK(!f.run("make_grey_box_set", {{"name", long_name}}).ok); // (replace: true to make it anew)
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", long_name}, {"replace", true}}).ok);
    GIANT_CHECK(f.state.scene.kits.size() == usize{10});
    GIANT_CHECK(!f.run("set_building_set", {{"name", long_name}, {"width", 5}}).ok); // its kits are its module
    // One stem in two folders, one file in two roles: each its own kit, nothing refused.
    fs::create_directories(f.folder / "a");
    fs::create_directories(f.folder / "b");
    write_box(f.folder / "a" / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "b" / "Wall.glb", {0, 0, -0.1f}, {2, 3, 0.1f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "s"}, {"files", {f.file("a/Wall.glb"), f.file("b/Wall.glb")}}, {"width", 4}, {"height", 3},
                                            {"thickness", 0.2}})
                    .ok);
    const std::string a = MeshLibrary::normalize(f.file("a/Wall.glb"));
    GIANT_CHECK(f.run("set_building_set", {{"name", "s"},
                                           {"pieces", {{{"role", "wall"}, {"mesh", a}},
                                                       {{"role", "wall"}, {"mesh", MeshLibrary::normalize(f.file("b/Wall.glb"))}},
                                                       {{"role", "floor"}, {"mesh", a}},
                                                       {{"role", "window"}, {"mesh", a}}}}})
                    .ok);
    const usize kits_before = f.state.scene.kits.size();
    const ai::CommandResult r = f.run("place_building_pieces", {{"set", "s"},
                                                                {"pieces", {{{"role", "wall"}, {"at", at(0, 0, 0)}, {"variant", 0}},
                                                                            {{"role", "wall"}, {"at", at(0, 0, 0)}, {"variant", 1}},
                                                                            {{"role", "floor"}, {"at", at(0, 0, 0)}},
                                                                            {{"role", "window"}, {"at", at(0, 0, 0)}}}}});
    GIANT_CHECK(r.ok);
    // A wall and a window of one file fit alike but are two kits, each named for its role.
    GIANT_CHECK(r.value["kits_made"].size() == usize{4});
    const world::Kit* wall_kit = f.state.scene.find_kit(f.state.scene.find(r.value["ids"][0].get<world::EntityId>())->kit);
    const world::Kit* window_kit = f.state.scene.find_kit(f.state.scene.find(r.value["ids"][3].get<world::EntityId>())->kit);
    GIANT_CHECK(wall_kit != window_kit && wall_kit->pieces.size() > 1 && window_kit->pieces.size() > 1);
    GIANT_CHECK(wall_kit->name.starts_with("s: wall ") && window_kit->name.starts_with("s: window "));
    // Not breakable any more: placed again, another kit (the old placements keep theirs).
    GIANT_CHECK(f.run("set_building_set", {{"name", "s"}, {"breakable", false}}).ok);
    const ai::CommandResult again = f.run("place_building_pieces", {{"set", "s"}, {"pieces", {{{"role", "wall"}, {"at", at(0, 0, 0)}, {"variant", 0}}}}});
    GIANT_CHECK(again.ok && again.value["kits_made"].size() == usize{1});
    GIANT_CHECK(!f.state.scene.find_kit(again.value["kits_made"][0].get<std::string>())->breakable);
    GIANT_CHECK(f.state.scene.find_kit(again.value["kits_made"][0].get<std::string>())->pieces.size() == usize{1}); // (not cut)
    GIANT_CHECK(f.state.scene.kits.size() == kits_before + 5);
    // Another set whose long name differs only past the cut cannot take the first one's kits.
    GIANT_CHECK(!f.run("make_grey_box_set", {{"name", long_name + "x"}}).ok);
    // Names a scene cannot keep: a | refused in files.
    GIANT_CHECK(!f.run("make_building_set", {{"name", "p"}, {"files", {f.file("Wall|A.glb")}}}).ok);
}

GIANT_TEST("building sets: a folder's files a scene cannot keep are skipped and said, weights of nothing pick alike") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    // (Windows has no such files: it takes no | in a name, and keeps every name as Unicode.)
#ifdef _WIN32
    const usize unkept = 0;
#else
    const usize unkept = 2;
    write_box(f.folder / "Wall|B.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / std::string("Wall_\xE9.glb"), {0, 0, -0.1f}, {4, 3, 0.1f}); // Latin-1, not UTF-8
#endif
    const ai::CommandResult r = f.run("make_building_set", {{"fill", false}, {"name", "s"}, {"folder", path_to_utf8(f.folder)}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["pieces"].size() == usize{1});
    GIANT_CHECK((r.value.contains("skipped") ? r.value["skipped"].size() : usize{0}) == unkept);
    GIANT_CHECK(!world::save_scene(f.state.scene).empty()); // (it saves)
    // Two walls weighing nothing: both still picked, by place.
    write_box(f.folder / "Wall2.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    GIANT_CHECK(f.run("set_building_set", {{"name", "s"},
                                           {"pieces", {{{"role", "wall"}, {"mesh", MeshLibrary::normalize(f.file("Wall.glb"))}, {"weight", 0}},
                                                       {{"role", "wall"}, {"mesh", MeshLibrary::normalize(f.file("Wall2.glb"))}, {"weight", 0}}}}})
                    .ok);
    Json pieces = Json::array();
    for (int i = 0; i < 16; ++i) pieces.push_back({{"role", "wall"}, {"at", at(4.0 * i, 0, 0)}});
    const ai::CommandResult placed = f.run("place_building_pieces", {{"set", "s"}, {"pieces", pieces}});
    GIANT_CHECK(placed.ok && placed.value["kits_made"].size() == usize{2});
}

GIANT_TEST("building walls: a line fills with whole walls, a half gap takes a half wall, any other gap a cut wall, posts on the points") {
    world::BuildingSet set;
    set.name = "s";
    set.width = 4.0f;
    set.pieces = {{BuildingRole::wall, "w.glb", "", 1.0f}, {BuildingRole::half_wall, "h.glb", "", 1.0f}, {BuildingRole::corner, "c.glb", "", 1.0f}};
    const std::vector<DVec3> line{{0, 2, 0}, {10, 2, 0}, {10, 2, -3}};
    usize cut = 0;
    const std::vector<PiecePlace> p = plan_walls(set, line, false, true, &cut);
    // 10 m: two walls and a half; 3 m: a wall cut to 3/4; three posts.
    usize walls = 0, halves = 0, posts = 0;
    for (const PiecePlace& w : p) {
        walls += w.role == BuildingRole::wall;
        halves += w.role == BuildingRole::half_wall;
        posts += w.role == BuildingRole::corner;
        GIANT_CHECK_NEAR(w.at.y, 2.0, 1e-12);
    }
    GIANT_CHECK(walls == 3 && halves == 1 && posts == 3 && cut == 1);
    GIANT_CHECK_NEAR(p[1].at.x, 4.0, 1e-9);
    GIANT_CHECK(p[2].role == BuildingRole::half_wall);
    GIANT_CHECK_NEAR(p[2].at.x, 8.0, 1e-9);
    // The second side runs along -z: yaw 90, cut to 0.75.
    GIANT_CHECK_NEAR(p[3].yaw, 90.0f, 1e-4);
    GIANT_CHECK_NEAR(p[3].stretch, 0.75f, 1e-6);
    // A side a hair under whole modules (float points on a grid) cuts nothing.
    const std::vector<DVec3> grid{{0, 0, 0}, {7.9999999, 0, 0}};
    GIANT_CHECK(plan_walls(set, grid, false, false, &cut).size() == usize{2} && cut == 0);
    // Closed: the last side back to the first point, a post on each point once.
    const std::vector<DVec3> square{{0, 0, 0}, {8, 0, 0}, {8, 0, 8}, {0, 0, 8}};
    const std::vector<PiecePlace> room = plan_walls(set, square, true, true, &cut);
    GIANT_CHECK(room.size() == usize{8 + 4});
}

GIANT_TEST("building rooms: walls round, floor tiles inside along the first side, a ceiling a storey up, one undo") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    // An L-shaped room 12 x 8 with a 4 x 4 bite: 3 x 2 cells of 4 m but the one in the bite.
    const Json outline = {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(4, 0, 8), at(4, 0, 4), at(0, 0, 4)};
    const ai::CommandResult r = f.run("build_room", {{"set", "grey box"}, {"points", outline}, {"ceiling", true}});
    GIANT_CHECK(r.ok);
    usize walls = 0, floors = 0, posts = 0, ceilings = 0;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name == "wall") ++walls;
        if (e.name == "corner") ++posts;
        if (e.name == "floor") {
            if (e.transform.position.y > 1.0) ++ceilings;
            else ++floors;
        }
    }
    GIANT_CHECK(walls == usize{(12 + 8 + 8 + 4 + 4 + 4) / 4});
    GIANT_CHECK(posts == usize{6});
    GIANT_CHECK(floors == usize{5} && ceilings == usize{5});
    GIANT_CHECK(r.value["walls_cut"].get<usize>() == usize{0});
    // Every floor tile inside the outline, none in the bite.
    KitBoxes boxes;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "floor" || e.transform.position.y > 1.0) continue;
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        const double mx = (b->lo.x + b->hi.x) * 0.5;
        const double mz = (b->lo.z + b->hi.z) * 0.5;
        GIANT_CHECK(mx > 0 && mx < 12 && mz > 0 && mz < 8 && !(mx < 4 && mz > 4));
        GIANT_CHECK_NEAR(b->hi.y, 0.0, 1e-4);
    }
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.entities().empty());
    // Refused: too many pieces at once, no such set, points all in one place.
    GIANT_CHECK(!f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(1e6, 0, 0)}}}).ok);
    GIANT_CHECK(!f.run("build_walls", {{"set", "none"}, {"points", {at(0, 0, 0), at(4, 0, 0)}}}).ok);
    GIANT_CHECK(!f.run("build_walls", {{"set", "grey box"}, {"points", {at(1, 0, 1), at(1, 0, 1)}}}).ok);
    // A turned room: walls meet its corners, floors follow its sides.
    const double c = std::cos(0.5), s = std::sin(0.5);
    const auto turned = [&](double x, double z) { return at(x * c - z * s, 0, x * s + z * c); };
    const ai::CommandResult t = f.run("build_room", {{"set", "grey box"}, {"points", {turned(0, 0), turned(8, 0), turned(8, 8), turned(0, 8)}}});
    GIANT_CHECK(t.ok);
    usize turned_floors = 0;
    for (const Json& id : t.value["ids"]) turned_floors += f.state.scene.find(id.get<world::EntityId>())->name == "floor";
    GIANT_CHECK(turned_floors == usize{4});
}

GIANT_TEST("building tool: points land on the module grid at the first point's height, a room closes near its first point") {
    bool closing = true;
    const DVec3 first = build_point({3.1, 1.25, -5.9}, 4.0, false, {}, false, &closing);
    GIANT_CHECK(first == (DVec3{4.0, 1.25, -4.0}) && !closing);
    GIANT_CHECK(build_point({3.1, 1.25, -5.9}, 4.0, true, {}, false, nullptr) == (DVec3{3.1, 1.25, -5.9})); // Ctrl: off the grid
    const std::vector<DVec3> room{{0, 2, 0}, {8, 2, 0}, {8, 2, 8}};
    GIANT_CHECK(build_point({0.4, 7.0, 9.6}, 4.0, false, room, true, &closing) == (DVec3{0.0, 2.0, 8.0}) && !closing);
    GIANT_CHECK(build_point({1.0, 7.0, 0.9}, 4.0, true, room, true, &closing) == room[0] && closing);
    GIANT_CHECK(build_point({1.0, 7.0, 0.9}, 4.0, true, room, false, &closing) == (DVec3{1.0, 2.0, 0.9}) && !closing); // walls: no closing
    // The tool picks the first set when none is named.
    Fixture f;
    register_viewport_commands(f.commands, f.state);
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const ai::CommandResult t =
        f.run("set_viewport_tool", {{"tool", "build"}, {"build_mode", "building"}, {"build_storeys", 3}, {"build_roof", false}, {"build_pitch", 40}});
    GIANT_CHECK(t.ok && t.value["build_set"] == "grey box" && t.value["build_mode"] == "building" && t.value["tool"] == "build");
    GIANT_CHECK(t.value["build_storeys"] == 3 && t.value["build_roof"] == false && t.value["build_pitch"] == 40.0);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"build_pitch", 80}}).ok);
}

GIANT_TEST("building walls: a cut wall made along z is shortened, not thinned, and ends where its side ends") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {-0.1f, 0, -2}, {0.1f, 3, 2}); // made along z, origin in its middle
    write_box(f.folder / "Pillar.glb", {-0.15f, 0, -0.15f}, {0.15f, 3, 0.15f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "t"}, {"folder", path_to_utf8(f.folder)}}).ok);
    // 4 m, then 2 m along x through a straight point (no post there), 3 m along -z.
    const ai::CommandResult r =
        f.run("build_walls", {{"set", "t"}, {"points", {at(0, 0, 0), at(4, 0, 0), at(6, 0, 0), at(6, 0, -3)}}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["walls_cut"].get<usize>() == usize{2});
    usize posts = 0;
    KitBoxes boxes;
    bool found_half = false, found_three = false;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name == "pillar") {
            ++posts;
            GIANT_CHECK(!(std::abs(e.transform.position.x - 4.0) < 1e-9)); // (the straight point has none)
            continue;
        }
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        if (std::abs(b->lo.x - 4.0) < 1e-4) {
            found_half = true;
            GIANT_CHECK_NEAR(b->hi.x, 6.0, 1e-4);  // ends where the side ends
            GIANT_CHECK_NEAR(b->hi.z - b->lo.z, 0.2, 1e-4); // as thick as ever
        }
        if (std::abs(b->hi.x - 6.1) < 1e-4 && std::abs(b->lo.z + 3.0) < 1e-4) {
            found_three = true;
            GIANT_CHECK_NEAR(b->hi.z, 0.0, 1e-4);
        }
    }
    GIANT_CHECK(found_half && found_three);
    GIANT_CHECK(posts == usize{3});
    // Cut kits are made once a length and shared.
    const usize kits = f.state.scene.kits.size();
    GIANT_CHECK(f.run("build_walls", {{"set", "t"}, {"points", {at(0, 0, 10), at(6, 0, 10)}}}).ok);
    GIANT_CHECK(f.state.scene.kits.size() == kits);
}

GIANT_TEST("building walls: a wall with a window of glass cut to fill a gap has its glass cut at its own size") {
    BreakFixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    // The set's plain wall as one written by hand: a block and a pane.
    const ai::CommandResult first = f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(4, 0, 0)}}, {"corners", false}});
    GIANT_CHECK(first.ok && !first.value["ids"].empty());
    const std::string name = f.state.scene.find(first.value["ids"][0].get<world::EntityId>())->kit;
    world::Kit* wall = nullptr;
    for (world::Kit& k : f.state.scene.kits) wall = k.name == name ? &k : wall;
    GIANT_CHECK(wall != nullptr);
    if (wall == nullptr) return;
    world::KitPiece pane;
    pane.shape = world::Shape::cube;
    pane.transform.position = {2.0, 1.5, 0.3};
    pane.transform.scale = {2.0f, 1.0f, 0.02f};
    pane.material.surface = world::Surface::glass;
    world::KitPiece brick;
    brick.shape = world::Shape::cube;
    brick.transform.position = {2.0, 1.5, 0.0};
    brick.transform.scale = {4.0f, 3.0f, 0.2f};
    wall->pieces = {brick, pane};
    wall->breakable = true;
    const usize own = wall->pieces.size();
    const auto cut_wall = [&](double z) {
        const ai::CommandResult r = f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, z), at(7, 0, z)}}, {"corners", false}});
        if (!r.ok) std::printf("  build_walls: %s\n", r.error.c_str());
        GIANT_CHECK(r.ok);
        for (const world::Kit& k : f.state.scene.kits) {
            if (k.name.starts_with(name + " cut ")) return &k;
        }
        GIANT_CHECK(false);
        return static_cast<const world::Kit*>(nullptr);
    };
    const auto shatter = [&] { // (as a game's start does)
        f.state.game_mode = true;
        const usize made = shatter_glass_by_default(f.state);
        f.state.game_mode = false;
        return made;
    };
    // Simulated once: the wall has its shards, in several ways. One cut to 3 m then has none till it is simulated again.
    GIANT_CHECK(shatter() == 1);
    const world::Kit* cut = cut_wall(20.0);
    if (cut == nullptr) return;
    GIANT_CHECK(cut->pieces.size() == own && cut->other_cuts.empty() && std::abs(cut->pieces.back().transform.scale.x - 1.5f) < 1e-4f);
    GIANT_CHECK(shatter() == 1);
    cut = cut_wall(30.0); // (the same kit again, not "something else")
    if (cut == nullptr) return;
    GIANT_CHECK(cut->pieces.size() > own && !cut->other_cuts.empty());
    for (usize i = own; i < cut->pieces.size(); ++i) GIANT_CHECK(std::abs(cut->pieces[i].transform.position.x - 1.5) < 0.75 && cut->pieces[i].transform.scale.x == 1.0f);
    // Cut to 2.6 m while the game runs, when nothing cuts glass: it takes the wall's own shards, as long as it is.
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 35), at(6.6, 0, 35)}}, {"corners", false}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    const world::Kit* full = f.state.scene.find_kit(name);
    const auto ran = std::find_if(f.state.scene.kits.begin(), f.state.scene.kits.end(), [&](const world::Kit& k) { return k.name.starts_with(name + " cut 0.65"); });
    GIANT_CHECK(ran != f.state.scene.kits.end());
    if (ran == f.state.scene.kits.end()) return;
    GIANT_CHECK(ran->pieces.size() == full->pieces.size() && ran->pieces.size() > own && ran->other_cuts.size() == full->other_cuts.size() && !ran->other_cuts.empty());
    const auto short_of = [&](const world::Kit& was, const world::Kit& now) {
        for (usize i = own; i < now.pieces.size(); ++i) {
            GIANT_CHECK(now.pieces[i].parent == 1 && std::abs(now.pieces[i].transform.position.x - 0.65 * was.pieces[i].transform.position.x) < 1e-3);
            GIANT_CHECK_NEAR(now.pieces[i].transform.scale.x, 0.65f * was.pieces[i].transform.scale.x, 1e-3f);
        }
    };
    short_of(*full, *ran);
    for (usize w = 0; w < ran->other_cuts.size() && w < full->other_cuts.size(); ++w) short_of(*(full->other_cuts.begin() + w), *(ran->other_cuts.begin() + w));
    // A kit cut to break in several ways (its whole look first): each way of the one cut to fit is as long as it is.
    for (world::Kit& k : f.state.scene.kits) {
        if (k.name != name) continue;
        const auto block = [](double x, float wide) {
            world::KitPiece p;
            p.shape = world::Shape::cube;
            p.transform.position = {x, 1.5, 0.0};
            p.transform.scale = {wide, 3.0f, 0.2f};
            return p;
        };
        k.pieces = {block(2.0, 4.0f), block(1.0, 2.0f), block(3.0, 2.0f)};
        k.pieces[0].whole = true;
        world::Kit way;
        way.pieces = {k.pieces[0], block(0.5, 1.0f), block(2.5, 3.0f)};
        k.other_cuts.set({way});
        world::match_cuts(k);
    }
    const ai::CommandResult third = f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 40), at(6.8, 0, 40)}}, {"corners", false}});
    GIANT_CHECK(third.ok);
    const auto fits = std::find_if(f.state.scene.kits.begin(), f.state.scene.kits.end(), [&](const world::Kit& k) { return k.name.starts_with(name + " cut 0.7000"); });
    GIANT_CHECK(fits != f.state.scene.kits.end());
    if (fits == f.state.scene.kits.end()) return;
    GIANT_CHECK(fits->pieces.size() == 3 && fits->other_cuts.size() == 1);
    const world::Kit& way = *fits->other_cuts.begin();
    GIANT_CHECK(way.name.starts_with(fits->name) && way.pieces.size() == 3 && way.pieces[0] == fits->pieces[0] && way.breakable);
    GIANT_CHECK_NEAR(way.pieces[2].transform.position.x, 1.75, 1e-4);
    GIANT_CHECK_NEAR(way.pieces[2].transform.scale.x, 2.1f, 1e-4f);
}

GIANT_TEST("building rooms: options, stand-ins, redo, a first side of no length, and outlines that would stall") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const Json square = {at(0, 0, 0), at(8, 0, 0), at(8, 0, 8), at(0, 0, 8)};
    // Only a floor and a ceiling (the grey box has no ceiling piece: its floors, a storey up).
    const ai::CommandResult r = f.run("build_room", {{"set", "grey box"}, {"points", square}, {"walls", false}, {"ceiling", true}});
    GIANT_CHECK(r.ok && r.value["ids"].size() == usize{8});
    usize up = 0;
    for (const Json& id : r.value["ids"]) up += f.state.scene.find(id.get<world::EntityId>())->transform.position.y > 2.9;
    GIANT_CHECK(up == usize{4});
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.entities().empty());
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.state.scene.entities().size() == usize{8});
    // A first side of no length: the floor follows the first side with one.
    const ai::CommandResult z = f.run("build_room", {{"set", "grey box"}, {"points", {at(20, 0, 0), at(20, 0, 0), at(28, 0, 0), at(28, 0, 8), at(20, 0, 8)}}});
    usize floors = 0;
    for (const Json& id : z.value["ids"]) floors += f.state.scene.find(id.get<world::EntityId>())->name == "floor";
    GIANT_CHECK(z.ok && floors == usize{4});
    // No corner piece: a pillar stands in; no floor piece: said.
    GIANT_CHECK(f.run("set_building_set", {{"name", "grey box"},
                                           {"pieces", {{{"role", "wall"}, {"kit", "grey box: wall"}}, {{"role", "pillar"}, {"kit", "grey box: pillar"}}}}})
                    .ok);
    const ai::CommandResult p = f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 40), at(8, 0, 40), at(8, 0, 48)}}});
    usize pillars = 0;
    for (const Json& id : p.value["ids"]) pillars += f.state.scene.find(id.get<world::EntityId>())->name == "pillar";
    GIANT_CHECK(p.ok && pillars == usize{3});
    GIANT_CHECK(!f.run("build_room", {{"set", "grey box"}, {"points", square}}).ok);
    // A long thin outline whose first side is a short diagonal: no stall (row by row), refused or built quickly.
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", "g2"}}).ok);
    Json sliver = Json::array({at(0, 0, 0), at(0.5, 0, 0.5)});
    for (int i = 1; i <= 1020; ++i) sliver.push_back(at(0.5 + 11400.0 * i / 1020, 0, 0.5));
    sliver.push_back(at(11400.5, 0, 0.0));
    const auto t0 = std::chrono::steady_clock::now();
    const ai::CommandResult s = f.run("build_room", {{"set", "g2"}, {"points", sliver}, {"walls", false}, {"ceiling", true}});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("    an 11 km sliver: %.0f ms (%s)\n", ms, s.ok ? "built" : s.error.c_str());
    GIANT_CHECK(ms < 3000.0);
    // An open line is not counted as closed: 18,000 walls of 50 m go (closed, that line would be refused).
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", "big"}, {"width", 50}, {"height", 3}}).ok);
    GIANT_CHECK(f.run("build_walls", {{"set", "big"}, {"points", {at(0, 0, -100), at(9e5, 0, -100)}}, {"corners", false}}).ok);
    GIANT_CHECK(!f.run("build_walls", {{"set", "big"}, {"points", {at(0, 0, -200), at(9e5, 0, -200), at(9e5, 0, -300)}}, {"closed", true}}).ok);
}

GIANT_TEST("building tool: Shift sides step by eighths of a turn and whole modules; the tool's set must exist") {
    const std::vector<DVec3> one{{0, 1, 0}};
    bool closing = false;
    const DVec3 along = build_point({9.3, 5.0, 0.7}, 4.0, false, one, false, &closing, true);
    GIANT_CHECK(along == (DVec3{8.0, 1.0, 0.0}));
    const DVec3 diagonal = build_point({6.1, 5.0, 5.4}, 4.0, false, one, false, &closing, true);
    GIANT_CHECK_NEAR(diagonal.x, diagonal.z, 1e-9);
    GIANT_CHECK_NEAR(std::sqrt(diagonal.x * diagonal.x + diagonal.z * diagonal.z), 8.0, 1e-9);
    Fixture f;
    register_viewport_commands(f.commands, f.state);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"build_set", "nope"}}).ok);
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", "b"}}).ok);
    GIANT_CHECK(f.run("set_viewport_tool", {{"tool", "build"}, {"build_set", "b"}}).ok);
    GIANT_CHECK(f.run("remove_building_set", {{"name", "b"}}).ok);
    // (Its set gone: the tool takes the first there is.)
    GIANT_CHECK(f.run("set_viewport_tool", {{"tool", "build"}}).value["build_set"] == "grey box");
}

GIANT_TEST("building draw cost: a 20,000-piece street shares its meshes and materials, unbroken pieces draw as whole boxes") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    const std::unique_ptr<render::Renderer> renderer = render::Renderer::create(*device);
    ai::CommandRegistry commands;
    MeshLibrary meshes(renderer.get());
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    register_building_commands(commands, state);
    const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };
    GIANT_CHECK(run("make_grey_box_set", Json::object()).ok);
    // 500 houses of 40 pieces: rooms 12 x 8 with walls, floor and ceiling, three storeys tall in walls.
    usize pieces = 0;
    for (int h = 0; h < 500 && pieces < 20000; ++h) {
        const double x = (h % 25) * 16.0;
        const double z = (h / 25) * 12.0;
        const ai::CommandResult r = run("build_room", {{"set", "grey box"},
                                                     {"points", {at(x, 0, z), at(x + 12, 0, z), at(x + 12, 0, z + 8), at(x, 0, z + 8)}},
                                                     {"ceiling", true}});
        GIANT_CHECK(r.ok);
        pieces += r.value["ids"].size();
    }
    SceneFrame frame;
    const auto t0 = std::chrono::steady_clock::now();
    scene_frame(state.scene, *renderer, meshes, frame);
    const double first = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const auto t1 = std::chrono::steady_clock::now();
    scene_frame(state.scene, *renderer, meshes, frame);
    const double again = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    usize drawn = 0;
    for (const render::Instance& i : frame.instances) drawn += i.mesh != render::k_no_mesh;
    std::printf("    %zu pieces: %zu instances drawn, %zu materials, first frame %.0f ms, next %.1f ms\n", pieces, drawn,
                frame.materials.size(), first, again);
    // Every unbroken piece draws as its whole boxes: a wall as one, a window as four, a floor as one...
    GIANT_CHECK(drawn <= pieces * 4);
    GIANT_CHECK(drawn >= pieces);
    // ...and every placement shares the set's few looks (one material entry each, whatever the count).
    GIANT_CHECK(frame.materials.size() <= usize{8});
}

GIANT_TEST("building sets: a whole building is abandoned at once, no other, each piece still its own, and undone in one step") {
    Fixture f;
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    const std::unique_ptr<render::Renderer> renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr && f.run("make_grey_box_set").ok);
    if (renderer == nullptr) return;
    // Two houses of two storeys, a street of 4 m between them.
    std::vector<world::EntityId> houses[2];
    for (int h = 0; h < 2; ++h) {
        const double x = h * 16.0;
        const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", {at(x, 0, 0), at(x + 12, 0, 0), at(x + 12, 0, 8), at(x, 0, 8)}},
                                                            {"storeys", 2}, {"roof", "flat"}});
        GIANT_CHECK(r.ok);
        for (const Json& id : r.value["ids"]) houses[h].push_back(id.get<world::EntityId>());
    }
    // (A barrel by the wall is no piece of it.)
    world::Entity barrel;
    barrel.transform.position = {6.0, 0.5, -0.6};
    const world::EntityId beside = f.state.scene.add(barrel);
    GIANT_CHECK(!f.run("set_building_abandoned", {{"id", 999999}, {"abandoned", 0.5}}).ok);
    GIANT_CHECK(!f.run("set_building_abandoned", {{"id", houses[0][0]}, {"abandoned", 1.5}}).ok);
    const usize steps = f.commands.undo_history().size();
    ai::CommandResult r = f.run("set_building_abandoned", {{"id", houses[0].back()}, {"abandoned", 0.8}});
    GIANT_CHECK(r.ok && r.value["building"] == houses[0].size() && r.value["changed"].size() == houses[0].size());
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1);
    const auto left = [&](world::EntityId id) { return f.state.scene.find(id)->material.grime.abandoned; };
    for (const world::EntityId id : houses[0]) GIANT_CHECK(left(id) == 0.8f);
    for (const world::EntityId id : houses[1]) GIANT_CHECK(!left(id));
    GIANT_CHECK(!left(beside));
    // Drawn so: the one house's pieces, not the other's of the same kits; a piece put back clean stays clean.
    GIANT_CHECK(f.run("set_entity", {{"id", houses[0][0]}, {"grime", {{"abandoned", 0}}}}).ok);
    SceneFrame frame;
    scene_frame(f.state.scene, *renderer, f.meshes, frame);
    usize wrong = 0, empty = 0;
    for (const render::Instance& i : frame.instances) {
        if (i.mesh == render::k_no_mesh) continue;
        const float drawn = frame.materials[i.material].grime_abandoned;
        empty += drawn == 0.8f;
        wrong += drawn != 0.0f && (drawn != 0.8f || i.position.x > 14.0);
    }
    GIANT_CHECK(wrong == 0 && empty >= houses[0].size() - 1);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    for (const world::EntityId id : houses[0]) GIANT_CHECK(!left(id));
    // The same again changes nothing and is no step; a thing that is no piece is set alone.
    r = f.run("set_building_abandoned", {{"id", houses[0][0]}, {"abandoned", nullptr}});
    GIANT_CHECK(r.ok && r.value["changed"].empty() && f.commands.undo_history().size() == steps);
    r = f.run("set_building_abandoned", {{"id", beside}, {"abandoned", 1}});
    GIANT_CHECK(r.ok && r.value["building"] == 1 && left(beside) == 1.0f);
    // Turned half way between the axes, a street of 4 m still parts two rows (their boxes along the axes overlap over it).
    const double c = std::sqrt(0.5);
    const auto turned = [&](double along, double across) { return at(200.0 + (along - across) * c, 0, (along + across) * c); };
    usize built[2] = {};
    world::EntityId one = 0;
    for (int h = 0; h < 2; ++h) {
        const double z = h * 12.0;
        const ai::CommandResult house = f.run("build_building", {{"set", "grey box"}, {"points", {turned(0, z), turned(12, z), turned(12, z + 8), turned(0, z + 8)}}, {"roof", "flat"}});
        GIANT_CHECK(house.ok);
        built[h] = house.value["ids"].size();
        if (h == 0 && built[h] > 0) one = house.value["ids"][0].get<world::EntityId>();
    }
    r = f.run("set_building_abandoned", {{"id", one}, {"abandoned", 1}});
    GIANT_CHECK(r.ok && r.value["building"] == built[0] && built[1] > 0 && !r.value.contains("warning"));
    // A piece whose mesh is not there yet has no box to touch with: told, not passed over in silence.
    world::BuildingPiece late;
    late.mesh = "not_here_yet.glb";
    f.state.scene.building_sets[0].pieces.push_back(late);
    world::Kit kit;
    kit.name = f.state.scene.building_sets[0].name + ": wall not_here_yet";
    kit.pieces.resize(1);
    kit.pieces[0].shape = world::Shape::mesh;
    kit.pieces[0].mesh = late.mesh;
    f.state.scene.kits.push_back(kit);
    world::Entity waits;
    waits.name = "wall";
    waits.shape = world::Shape::kit;
    waits.kit = kit.name;
    waits.transform.position = f.state.scene.find(one)->transform.position;
    const world::EntityId unread = f.state.scene.add(waits);
    r = f.run("set_building_abandoned", {{"id", one}, {"abandoned", 0.5}});
    GIANT_CHECK(r.ok && r.value["building"] == built[0] && r.value.contains("warning") && !left(unread));
}

GIANT_TEST("building sets: things made into a kit, or breakable, hand how abandoned they were to their placement") {
    Fixture f;
    const auto wall = [&](double x, std::optional<float> left) {
        world::Entity e;
        e.transform.position = {x, 1.0, 0.0};
        e.transform.scale = {2.0f, 2.0f, 0.2f};
        e.material.grime.abandoned = left;
        return f.state.scene.add(e);
    };
    const auto left = [&](world::EntityId id) { return f.state.scene.find(id)->material.grime.abandoned; };
    // All alike: the placement's, which its card and a whole building's command then change.
    ai::CommandResult r = f.run("create_kit", {{"name", "old"}, {"from_entities", {wall(0.0, 0.7f), wall(2.0, 0.7f)}}, {"replace_entities", true}});
    GIANT_CHECK(r.ok);
    const world::Entity& placed = f.state.scene.entities().back();
    GIANT_CHECK(placed.kit == "old" && placed.material.grime.abandoned == 0.7f);
    for (const world::KitPiece& p : f.state.scene.find_kit("old")->pieces) GIANT_CHECK(!p.material.grime.abandoned);
    // Each its own: kept in the pieces.
    r = f.run("create_kit", {{"name", "mixed"}, {"from_entities", {wall(10.0, 0.7f), wall(12.0, std::nullopt)}}, {"replace_entities", true}});
    GIANT_CHECK(r.ok && !f.state.scene.entities().back().material.grime.abandoned);
    GIANT_CHECK(f.state.scene.find_kit("mixed")->pieces[0].material.grime.abandoned == 0.7f);
    // Made breakable: one kit for walls that differ in this alone, each as it was.
    const world::EntityId clean = wall(20.0, std::nullopt), empty = wall(30.0, 0.7f);
    const usize kits = f.state.scene.kits.size();
    r = f.run("make_breakable", {{"ids", {clean, empty}}});
    GIANT_CHECK(r.ok && f.state.scene.kits.size() == kits + 1);
    GIANT_CHECK(f.state.scene.find(clean)->shape == world::Shape::kit && f.state.scene.find(clean)->kit == f.state.scene.find(empty)->kit);
    GIANT_CHECK(!left(clean) && left(empty) == 0.7f);
}

GIANT_TEST("wedges: a box with a sloping top by its name alone, as wide, high and deep as it says") {
    Fixture f;
    const MeshLibrary::Wedge wedge{1.0f, 0.0f, 1.5f, 0.2f};
    GIANT_CHECK(MeshLibrary::wedge_path(wedge) == "@wedge/1000x0x1500x200");
    const std::optional<MeshLibrary::Wedge> back = MeshLibrary::wedge_size("@wedge/1000x0x1500x200");
    GIANT_CHECK(back && std::abs(back->width - 1.0f) < 1e-6f && back->from == 0.0f && std::abs(back->to - 1.5f) < 1e-6f && std::abs(back->depth - 0.2f) < 1e-6f);
    GIANT_CHECK(MeshLibrary::normalize("@wedge/1000x0x1500x200") == "@wedge/1000x0x1500x200");
    for (const char* bad : {"@wedge/", "@wedge/1000x0x0x200", "@wedge/0x1x1x1", "@wedge/1x1x1x0", "@wedge/1x1x1", "@wedge/01x1x1x1",
                            "@wedge/1x1x1x1x1", "@wedge/1x-1x1x1", "@wedge/99999999x1x1x1"}) {
        GIANT_CHECK(!MeshLibrary::wedge_size(bad) && f.meshes.load(bad).mesh == nullptr);
    }
    const MeshLibrary::Loaded m = f.meshes.load("@wedge/1000x500x1500x200");
    GIANT_CHECK(m.mesh != nullptr);
    if (m.mesh != nullptr) {
        GIANT_CHECK_NEAR(m.mesh->box_min.x, 0.0f, 1e-5f);
        GIANT_CHECK_NEAR(m.mesh->box_max.x, 1.0f, 1e-5f);
        GIANT_CHECK_NEAR(m.mesh->box_min.y, 0.0f, 1e-5f);
        GIANT_CHECK_NEAR(m.mesh->box_max.y, 1.5f, 1e-5f);
        GIANT_CHECK_NEAR(m.mesh->box_min.z, -0.1f, 1e-5f);
        GIANT_CHECK_NEAR(m.mesh->box_max.z, 0.1f, 1e-5f);
    }
    // A point at one end is a mesh too (a gable's outer column).
    GIANT_CHECK(f.meshes.load("@wedge/1000x0x1500x200").mesh != nullptr);
}

GIANT_TEST("wedges: a mapping in the name lays the picture by the metre, one name a mapping") {
    Fixture f;
    MeshLibrary::Wedge wedge{2.0f, 0.5f, 1.5f, 0.2f};
    wedge.mapped = true;
    wedge.uv = {0.5, 0.0, 2.25, 0.0, -0.6667, -0.25};
    const std::string path = MeshLibrary::wedge_path(wedge);
    GIANT_CHECK(path == "@wedge/2000x500x1500x200~500000_0_250000_0_-666700_750000"); // (where it starts: within a repeat)
    const std::optional<MeshLibrary::Wedge> back = MeshLibrary::wedge_size(path);
    GIANT_CHECK(back && back->mapped && MeshLibrary::wedge_path(*back) == path && MeshLibrary::normalize(path) == path);
    GIANT_CHECK_NEAR(back->uv[4], -0.6667, 1e-9);
    for (const char* bad : {"@wedge/1x1x1x1~", "@wedge/1x1x1x1~1_2_3_4_5", "@wedge/1x1x1x1~1_2_3_4_5_6_7", "@wedge/1x1x1x1~01_0_0_0_1_0",
                            "@wedge/1x1x1x1~+1_0_0_0_1_0", "@wedge/1x1x1x1~1_0_1000000_0_1_0", "@wedge/1x1x1x1~1_0_-1_0_1_0", "@wedge/1x1x1x1~-0_0_0_0_1_0",
                            "@wedge/1x1x1x1~1_0_0_0_1_0x", "@wedge/1x1x1x1_1_0_0_0_1_0", "@wedge/1x1x1x1~1000000001_0_0_0_1_0", "@wedge/1x1x1x1~1__0_0_1_0"}) {
        GIANT_CHECK(!MeshLibrary::wedge_size(bad) && f.meshes.load(bad).mesh == nullptr);
    }
    GIANT_CHECK(MeshLibrary::wedge_size("@wedge/1x1x1x1~-5_0_0_0_1000000000_999999").has_value());
    const std::optional<geometry::ImportResult> made = MeshLibrary::made_import(path);
    GIANT_CHECK(made && made->has_uvs && f.meshes.load(path).mesh != nullptr);
    usize faces = 0;
    for (const geometry::Vertex& v : made->mesh.vertices) {
        GIANT_CHECK_NEAR(v.uv.u, 0.5f * v.position.x + 0.25f, 1e-5f);
        GIANT_CHECK_NEAR(v.uv.v, -0.6667f * v.position.y + 0.75f, 1e-5f);
        if (std::abs(v.normal.z) < 0.9f) continue;
        // (On the big faces: u grows along x, v down the picture as y falls; the far face is seen mirrored.)
        ++faces;
        GIANT_CHECK_NEAR(v.tangent.x, 1.0f, 1e-5f);
        GIANT_CHECK(v.bitangent_sign == (v.normal.z > 0.0f ? 1.0f : -1.0f));
    }
    GIANT_CHECK(faces == usize{8});
    // Without one: a cube's own uvs, as before.
    const std::optional<geometry::ImportResult> plain = MeshLibrary::made_import("@wedge/2000x500x1500x200");
    GIANT_CHECK(plain.has_value());
    for (const geometry::Vertex& v : plain->mesh.vertices) GIANT_CHECK(v.uv.u >= 0.0f && v.uv.u <= 1.0f && v.uv.v >= 0.0f && v.uv.v <= 1.0f);
    GIANT_CHECK(!MeshLibrary::made_import("Wall.glb").has_value());
    // A sliver, and a mapping that is no number: still a name that is a wedge.
    MeshLibrary::Wedge thin{0.5f, 0.0001f, 0.0002f, 0.2f};
    thin.mapped = true;
    thin.uv = {std::nan(""), 1e9, 0.0, 0.0, 1.0, -1e-9};
    GIANT_CHECK(MeshLibrary::wedge_size(MeshLibrary::wedge_path(thin)).has_value());
    // Every mapping reads back as it was written.
    u64 seed = 7;
    for (int i = 0; i < 2000; ++i) {
        MeshLibrary::Wedge w{1.0f, 0.0f, 1.0f, 0.2f};
        w.mapped = true;
        for (double& c : w.uv) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            c = (static_cast<double>(seed >> 11) / 9007199254740992.0 - 0.5) * (i % 3 == 0 ? 2000.0 : 4.0);
        }
        const std::string name = MeshLibrary::wedge_path(w);
        const std::optional<MeshLibrary::Wedge> read = MeshLibrary::wedge_size(name);
        GIANT_CHECK(read && MeshLibrary::wedge_path(*read) == name);
    }
}

GIANT_TEST("building sets: a made gable and hip piece carry the wall's and roof's picture at its size, on from the pieces below") {
    Fixture f;
    // Walls 4 m by 3 m whose picture is 2 m wide and 1.5 m high (its top at the wall's top); roof slabs whose
    // picture is 2 m square from their low corner.
    write_mapped(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
    write_mapped(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    const ai::CommandResult r = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}});
    GIANT_CHECK(r.ok && r.value["made"].size() == usize{2});
    // The gable's picture: the wall's, carried on up from the wall's top (y 0 of the gable is y 3 of the wall).
    const auto wall_u = [](double x, double) { return x / 2.0; };
    const auto wall_v = [](double, double y) { return (3.0 - (y + 3.0)) / 1.5; };
    const auto roof_u = [](double x, double) { return x / 2.0; };
    const auto roof_v = [](double, double z) { return z / 2.0; };
    const Mapped gable = mapped_by(*f.state.scene.find_kit("s: gable"), false, wall_u, wall_v);
    GIANT_CHECK(gable.wedges >= usize{3} && gable.mapped == gable.wedges && gable.worst < 2e-3);
    // (A hip's near triangle lies half a turn round from the slabs, its corner on their low edge; the far one a
    // quarter turn, past their last edge.)
    const auto near_u = [](double x, double) { return -x / 2.0; };
    const auto near_v = [](double, double z) { return (4.0 - z) / 2.0; };
    const auto far_u = [](double, double z) { return (4.0 + z) / 2.0; };
    const auto far_v = [](double x, double) { return (4.0 - x) / 2.0; };
    const Mapped hip = mapped_by(*f.state.scene.find_kit("s: roof_hip"), true, near_u, near_v);
    GIANT_CHECK(hip.wedges >= usize{3} && hip.mapped == hip.wedges && hip.worst < 2e-3);
    // Built: a gable stretched to the roof's span and rise is made at that size (not scaled: its picture would
    // stretch), the same picture a metre, still on from its own low corner.
    const double pitch = 40.0;
    const ai::CommandResult house = f.run("build_building", {{"set", "s"}, {"points", Json{at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)}}, {"roof", "gable"}, {"pitch", pitch}});
    GIANT_CHECK(house.ok);
    usize gables = 0;
    KitBoxes boxes;
    for (const Json& id : house.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "gable") continue;
        ++gables;
        GIANT_CHECK(e.kit.find(" cut ") != std::string::npos);
        const Mapped cut = mapped_by(*f.state.scene.find_kit(e.kit), false, wall_u, wall_v);
        GIANT_CHECK(cut.wedges >= usize{3} && cut.mapped == cut.wedges && cut.scaled == usize{0} && cut.worst < 3e-3);
        // Where it stands: the picture of the wall under it, carried on up (the walls in its plane, whose top it
        // stands on; a wall is 2 pictures wide, so any of them counts the same).
        usize under = 0;
        for (const Json& other : house.value["ids"]) {
            const world::Entity& w = *f.state.scene.find(other.get<world::EntityId>());
            if (w.name != "wall" || w.kit.find(" cut ") != std::string::npos) continue;
            const Vec3 there = seen_from(e, w);
            if (std::abs(there.z) > 0.01f || std::abs(there.y - 3.0f) > 0.01f) continue;
            if (dot(rotate(e.transform.rotation, Vec3{1, 0, 0}), rotate(w.transform.rotation, Vec3{1, 0, 0})) < 0.99f) continue; // (a wall round the corner)
            ++under;
            const double off = off_beside(f.state.scene, e, w, false, [](double x, double) { return x / 2.0; }, [](double, double y) { return (3.0 - y) / 1.5; });
            GIANT_CHECK(off < 3e-3);
        }
        GIANT_CHECK(under == usize{2});
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        const double rise = 4.0 * std::tan(pitch * 3.14159265358979323846 / 180.0);
        GIANT_CHECK_NEAR(std::max(b->hi.x - b->lo.x, b->hi.z - b->lo.z), 8.0, 2e-3);
        GIANT_CHECK(b->hi.y - 3.0 > rise * 0.9 && b->hi.y - 3.0 <= rise + 0.1 * rise / 4.0 + 0.011); // (the roof as much higher as covers the walls' outer edges)
        // (Its hulls at the new size too: what it breaks into is what is drawn.)
        for (const world::KitPiece& p : f.state.scene.find_kit(e.kit)->pieces) {
            const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
            for (const Vec3& point : p.hull) GIANT_CHECK(wedge && point.x <= wedge->width + 1e-3f && point.y <= std::max(wedge->from, wedge->to) + 1e-3f);
        }
    }
    GIANT_CHECK(gables == usize{2});
    // A hip roof: its triangles cut to each row are made at their size too.
    const ai::CommandResult hipped = f.run("build_building", {{"set", "s"}, {"points", Json{at(40, 0, 0), at(52, 0, 0), at(52, 0, 8), at(40, 0, 8)}}, {"roof", "hip"}});
    GIANT_CHECK(hipped.ok);
    usize triangles = 0, far_ends = 0, beside_near = 0, beside_far = 0;
    for (const Json& id : hipped.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "roof_hip" || e.kit.find(" cut ") == std::string::npos) continue;
        ++triangles;
        const bool far_end = e.kit.ends_with(" far");
        far_ends += far_end ? usize{1} : usize{0};
        const Mapped cut = far_end ? mapped_by(*f.state.scene.find_kit(e.kit), true, far_u, far_v) : mapped_by(*f.state.scene.find_kit(e.kit), true, near_u, near_v);
        GIANT_CHECK(cut.mapped == cut.wedges && cut.scaled == usize{0} && cut.worst < 3e-3);
        // (Still a piece of the set, swapped and told as one.)
        const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
        GIANT_CHECK(piece && piece->role == world::BuildingRole::roof_hip && piece->far_end == far_end);
        // Where it lies: the picture of the whole slabs of its row (those in its slope's plane whose low edge
        // its corner is on; a slab is 2 pictures wide and deep, so any of the row counts the same).
        for (const Json& other : hipped.value["ids"]) {
            const world::Entity& slab = *f.state.scene.find(other.get<world::EntityId>());
            if (slab.name != "roof" || slab.kit.find(" cut ") != std::string::npos) continue;
            const Vec3 there = seen_from(e, slab);
            if (std::abs(there.y) > 0.01f || std::abs(there.z - 4.0f) > 0.01f) continue;
            (far_end ? beside_far : beside_near) += 1;
            GIANT_CHECK(off_beside(f.state.scene, e, slab, true, roof_u, roof_v) < 3e-3);
        }
    }
    GIANT_CHECK(triangles > usize{0} && far_ends * 2 == triangles && beside_near > usize{0} && beside_far > usize{0});
    // The same houses again make no kit and no mesh more; undo takes them whole.
    const usize kits = f.state.scene.kits.size();
    GIANT_CHECK(f.run("build_building", {{"set", "s"}, {"points", Json{at(80, 0, 0), at(92, 0, 0), at(92, 0, 8), at(80, 0, 8)}}, {"roof", "gable"}, {"pitch", pitch}}).ok);
    GIANT_CHECK(f.state.scene.kits.size() == kits);
    // Files without a picture's mapping: the made pieces as a grey box's, scaled to their cut as before.
    Fixture plain;
    write_box(plain.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(plain.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    write_box(plain.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(plain.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(plain.folder)}}).ok);
    for (const world::KitPiece& p : plain.state.scene.find_kit("s: gable")->pieces) GIANT_CHECK(p.mesh.find('~') == std::string::npos);
    // A wall read right from behind too (its far side mirrored): one side's picture, at its size, not the two mixed.
    Fixture two_sided;
    write_mapped(two_sided.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f, 1);
    write_box(two_sided.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(two_sided.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(two_sided.folder)}}).ok);
    const Mapped one_side = mapped_by(*two_sided.state.scene.find_kit("s: gable"), false, wall_u, wall_v);
    GIANT_CHECK(one_side.wedges >= usize{3} && one_side.mapped == one_side.wedges && one_side.worst < 2e-3);
    // A picture not laid flat on the wall: no size to carry, the gable as a grey box's.
    Fixture bent;
    write_mapped(bent.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f, 2);
    write_box(bent.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(bent.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(bent.folder)}}).ok);
    for (const world::KitPiece& p : bent.state.scene.find_kit("s: gable")->pieces) GIANT_CHECK(p.mesh.find('~') == std::string::npos);
}

GIANT_TEST("stretched meshes: a file's mesh by its name, its corners moved and its picture kept its size") {
    Fixture f;
    const std::string wall = MeshLibrary::normalize(path_to_utf8(f.folder / "Wall.glb"));
    write_mapped(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
    GIANT_CHECK(MeshLibrary::stretched_path(wall, {1, 1, 1}) == wall);
    const std::string cut = *MeshLibrary::stretched_path(wall, {0.6f, 1.0f, 1.0f});
    GIANT_CHECK(cut == wall + "#by=6000x10000x10000" && MeshLibrary::normalize(cut) == cut);
    const std::string about = *MeshLibrary::stretched_path(wall, {0.6f, 1.25f, 1.0f}, {1.0f, -0.5f, 0.0f});
    GIANT_CHECK(about == wall + "#by=6000x12500x10000@1000_-500_0");
    const std::optional<MeshLibrary::Stretched> back = MeshLibrary::stretched_name(about);
    GIANT_CHECK(back && back->mesh == wall && std::abs(back->by.y - 1.25f) < 1e-6f && std::abs(back->about.y + 0.5f) < 1e-6f);
    GIANT_CHECK(back && MeshLibrary::stretched_path(back->mesh, back->by, back->about) == about);
    GIANT_CHECK(!MeshLibrary::stretched_path(cut, {0.5f, 1, 1}).has_value()); // (not twice)
    for (const char* bad : {"#by=6000x10000x10000", "w.glb#by=", "w.glb#by=6000x10000", "w.glb#by=06000x10000x10000", "w.glb#by=0x10000x10000", "w.glb#by=10000x10000x10000",
                            "w.glb#by=6000x10000x10000x1", "w.glb#by=6000x10000x10000@", "w.glb#by=6000x10000x10000@1_2", "w.glb#by=6000x10000x10000@0_0_0",
                            "w.glb#by=6000x10000x10000@01_0_0", "w.glb#by=6000x10000x10000@-0_1_0", "w.glb#by=6000x10000x10000@+1_0_0", "w.glb#by=-6000x10000x10000",
                            "w.glb#by=999999999x10000x10000", "w.glb#by=6000x10000x10000@1_2_3 "}) {
        GIANT_CHECK(!MeshLibrary::stretched_name(bad));
    }
    // Loaded: as wide as it says; every corner shows what a wall 2.4 m wide of the same bricks would.
    const MeshLibrary::Loaded m = f.meshes.load(cut);
    GIANT_CHECK(m.mesh != nullptr && m.mesh->path == cut && m.mesh->has_uvs);
    if (m.mesh != nullptr) {
        GIANT_CHECK_NEAR(m.mesh->box_max.x, 2.4f, 1e-5f);
        GIANT_CHECK_NEAR(m.mesh->box_max.y, 3.0f, 1e-5f);
    }
    GIANT_CHECK(f.meshes.find(wall) == nullptr || f.meshes.find(wall) != m.mesh);
    const std::optional<geometry::ImportResult> made = MeshLibrary::made_import(cut);
    GIANT_CHECK(made && made->mesh.vertices.size() >= usize{8});
    for (const geometry::Vertex& v : made->mesh.vertices) {
        GIANT_CHECK_NEAR(v.uv.u, v.position.x / 2.0f, 1e-5f);
        GIANT_CHECK_NEAR(v.uv.v, (3.0f - v.position.y) / 1.5f, 1e-5f);
        GIANT_CHECK_NEAR(std::abs(v.normal.z), 1.0f, 1e-5f);
    }
    // About a point: what that point showed, it shows still (x 1 m is now at 0.6 m; y -0.5 m at -0.625 m).
    const std::optional<geometry::ImportResult> held = MeshLibrary::made_import(about);
    GIANT_CHECK(held.has_value());
    for (const geometry::Vertex& v : held->mesh.vertices) {
        GIANT_CHECK_NEAR(v.uv.u, 0.5f + (v.position.x - 0.6f) / 2.0f, 1e-5f);
        GIANT_CHECK_NEAR(v.uv.v, 3.5f / 1.5f - (v.position.y + 0.625f) / 1.5f, 1e-5f);
    }
    // The file exported anew and read again: its stretches are the new file's too.
    write_mapped(f.folder / "Wall.glb", {0, 0, -0.1f}, {5, 3, 0.1f}, false, 2.0f, 1.5f);
    GIANT_CHECK(f.meshes.load(wall).mesh != nullptr && f.meshes.reload(wall).mesh != nullptr);
    const MeshLibrary::Mesh* anew = f.meshes.find(cut);
    GIANT_CHECK(anew != nullptr);
    if (anew != nullptr) GIANT_CHECK_NEAR(anew->box_max.x, 3.0f, 1e-5f);
    // No such file, or no mesh that is stretched so: said, not made.
    GIANT_CHECK(f.meshes.load(wall + "x#by=6000x10000x10000").mesh == nullptr);
    GIANT_CHECK(f.meshes.load("@box/1000x1000x1000#by=6000x10000x10000").mesh != nullptr); // (a box has uvs too)
}

GIANT_TEST("building pieces cut to fit keep their picture's size: a wall cut to a gap and a roof's cut rows, on from their neighbours") {
    Fixture f;
    write_mapped(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
    write_mapped(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"breakable", false}}).ok);
    // 10 m by 8 m: the long sides end in a wall cut to 2 m (0.5 of it: not near a half wall's... a set with none).
    const ai::CommandResult house = f.run("build_building", {{"set", "s"}, {"points", Json{at(0, 0, 0), at(10, 0, 0), at(10, 0, 8), at(0, 0, 8)}}, {"roof", "gable"}, {"windows", 0}, {"door", false}});
    GIANT_CHECK(house.ok);
    const auto wall_u = [](double x, double) { return x / 2.0; };
    const auto wall_v = [](double, double y) { return (3.0 - y) / 1.5; };
    const auto roof_u = [](double x, double) { return x / 2.0; };
    const auto roof_v = [](double, double z) { return z / 2.0; };
    usize cut_walls = 0, cut_slabs = 0, walls_beside = 0, slabs_beside = 0;
    double roof_start = 0.0;
    for (const Json& id : house.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.kit.find(" cut ") == std::string::npos || (e.name != "wall" && e.name != "roof")) continue;
        const world::Kit& kit = *f.state.scene.find_kit(e.kit);
        GIANT_CHECK(kit.pieces.size() == usize{1});
        // Stretched by name, not by scale; still the set's piece (swapped and told as one).
        const Vec3 one{1.0f, 1.0f, 1.0f};
        GIANT_CHECK(MeshLibrary::stretched_name(kit.pieces[0].mesh).has_value() && kit.pieces[0].transform.scale == one);
        const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
        GIANT_CHECK(piece.has_value());
        (e.name == "wall" ? cut_walls : cut_slabs) += 1;
        const bool flat = e.name == "roof";
        for (const Json& other : house.value["ids"]) {
            const world::Entity& whole = *f.state.scene.find(other.get<world::EntityId>());
            if (whole.name != e.name || whole.kit.find(" cut ") != std::string::npos) continue;
            if (dot(rotate(e.transform.rotation, Vec3{1, 0, 0}), rotate(whole.transform.rotation, Vec3{1, 0, 0})) < 0.99f) continue;
            const Vec3 there = seen_from(e, whole);
            if (std::abs(flat ? there.y : there.z) > 0.01f || (!flat && std::abs(there.y) > 0.01f)) continue;
            if (flat) {
                ++slabs_beside;
                // (A row's depth is the slope's, no whole count of modules: its size, wherever it starts.)
                GIANT_CHECK(off_beside(f.state.scene, e, whole, true, roof_u, roof_v, true) < 2e-3);
                roof_start = std::max(roof_start, off_beside(f.state.scene, e, whole, true, roof_u, roof_v));
            } else {
                ++walls_beside;
                GIANT_CHECK(off_beside(f.state.scene, e, whole, false, wall_u, wall_v) < 2e-3);
            }
        }
        // Its box is the cut's (what snapping and picking go by).
        KitBoxes boxes;
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        if (e.name == "wall") GIANT_CHECK_NEAR(std::max(b->hi.x - b->lo.x, b->hi.z - b->lo.z), 2.0, 2e-3);
    }
    std::printf("    cut to fit: %zu walls (%zu beside whole ones), %zu roof slabs (%zu beside whole ones, starting %.4f of a repeat off at most)\n", cut_walls,
                walls_beside, cut_slabs, slabs_beside, roof_start);
    GIANT_CHECK(cut_walls == usize{2} && walls_beside >= usize{2} && cut_slabs > usize{0});
    // Undone and done again, then saved and loaded: the same kits, their stretched meshes there again.
    GIANT_CHECK(f.run("undo").ok && f.run("redo").ok);
    const std::vector<world::Kit> kits_built(f.state.scene.kits.begin(), f.state.scene.kits.end());
    const std::string saved = f.file("cut_to_fit.giantscene");
    GIANT_CHECK(f.run("save_scene", {{"path", saved}}).ok && f.run("load_scene", {{"path", saved}}).ok);
    GIANT_CHECK(std::vector<world::Kit>(f.state.scene.kits.begin(), f.state.scene.kits.end()) == kits_built);
    usize stretched_kept = 0;
    for (const world::Kit& k : f.state.scene.kits) {
        for (const world::KitPiece& p : k.pieces) {
            if (!MeshLibrary::stretched_name(p.mesh)) continue;
            ++stretched_kept;
            GIANT_CHECK(f.meshes.find(p.mesh) != nullptr);
        }
    }
    GIANT_CHECK(stretched_kept > usize{0});
    // While a game plays no file is read: a new cut is scaled, and no mesh is made (a cut made before is used).
    BreakFixture game;
    fs::create_directories(game.folder / "pictured");
    write_mapped(game.folder / "pictured" / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
    write_box(game.folder / "pictured" / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(game.run("make_building_set", {{"name", "pictured"}, {"folder", path_to_utf8(game.folder / "pictured")}, {"breakable", false}}).ok);
    GIANT_CHECK(game.run("build_walls", {{"set", "pictured"}, {"points", Json{at(100, 0, 0), at(110, 0, 0)}}}).ok);
    const usize meshes_editing = game.meshes.meshes().size();
    GIANT_CHECK(game.run("play", {{"on", true}}).ok && game.play.playing());
    const ai::CommandResult in_play = game.run("build_walls", {{"set", "pictured"}, {"points", Json{at(100, 0, 20), at(107, 0, 20)}}});
    const ai::CommandResult as_before = game.run("build_walls", {{"set", "pictured"}, {"points", Json{at(100, 0, 40), at(110, 0, 40)}}});
    // (A set's files are not placed at all while playing; whichever way, nothing is read or made.)
    GIANT_CHECK(in_play.ok == as_before.ok && game.meshes.meshes().size() == meshes_editing);
    std::printf("    building a set from files while playing: %s\n", in_play.ok ? "built" : in_play.error.c_str());
    for (const world::Kit& k : game.state.scene.kits) {
        if (!k.name.starts_with("pictured: ") || k.name.find(" cut 0.75") == std::string::npos) continue;
        for (const world::KitPiece& p : k.pieces) GIANT_CHECK(p.mesh.find("#by=") == std::string::npos && p.transform.scale.x != 1.0f);
    }
    GIANT_CHECK(game.run("play", {{"on", false}}).ok);
    // Cut to break too: the whole look (drawn until it breaks) keeps the picture's size; its pieces are the
    // file's cut ones, scaled as before; told as the set's piece still.
    Fixture breaking;
    write_mapped(breaking.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
    write_box(breaking.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(breaking.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(breaking.folder)}}).ok);
    const ai::CommandResult walls = breaking.run("build_walls", {{"set", "s"}, {"points", Json{at(0, 0, 0), at(10, 0, 0)}}});
    GIANT_CHECK(walls.ok);
    usize cut_breaking = 0;
    for (const Json& id : walls.value["ids"]) {
        const world::Entity& e = *breaking.state.scene.find(id.get<world::EntityId>());
        if (e.kit.find(" cut ") == std::string::npos) continue;
        ++cut_breaking;
        const world::Kit& kit = *breaking.state.scene.find_kit(e.kit);
        GIANT_CHECK(kit.pieces.size() > usize{1} && kit.pieces[0].whole && MeshLibrary::stretched_name(kit.pieces[0].mesh).has_value());
        for (usize i = 1; i < kit.pieces.size(); ++i) GIANT_CHECK(kit.pieces[i].mesh.find("#by=") == std::string::npos && kit.pieces[i].mesh.find("#cut/") != std::string::npos);
        GIANT_CHECK(world::kit_cut(kit) != 0 && building_piece_of(breaking.state.scene, e).has_value());
        for (const world::KitPiece& p : kit.pieces) GIANT_CHECK(breaking.meshes.find(p.mesh) != nullptr);
    }
    GIANT_CHECK(cut_breaking == usize{1});
    // Its file exported anew (a little taller) and the scene loaded: cut again, still its cut length, its whole
    // look still the stretched mesh, made again from the file as it is now.
    const std::string kept_scene = breaking.file("breaking.giantscene");
    GIANT_CHECK(breaking.run("save_scene", {{"path", kept_scene}}).ok);
    write_mapped(breaking.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3.2f, 0.1f}, false, 2.0f, 1.5f);
    const ai::CommandResult again = breaking.run("load_scene", {{"path", kept_scene}});
    GIANT_CHECK(again.ok && again.value.contains("kits_cut_again"));
    usize recut = 0;
    for (const world::Entity& e : breaking.state.scene.entities()) {
        if (e.kit.find(" cut ") == std::string::npos) continue;
        ++recut;
        const world::Kit& kit = *breaking.state.scene.find_kit(e.kit);
        GIANT_CHECK(kit.pieces.size() > usize{1} && kit.pieces[0].whole && MeshLibrary::stretched_name(kit.pieces[0].mesh).has_value());
        KitBoxes boxes;
        const std::optional<WorldBox> b = entity_box(breaking.state.scene, &breaking.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        GIANT_CHECK_NEAR(b->hi.x - b->lo.x, 2.0, 2e-3);
        GIANT_CHECK_NEAR(b->hi.y - b->lo.y, 3.2, 2e-3);
        const MeshLibrary::Mesh* whole = breaking.meshes.find(kit.pieces[0].mesh);
        GIANT_CHECK(whole != nullptr);
        if (whole != nullptr) {
            GIANT_CHECK_NEAR(whole->box_max.x, 2.0f, 2e-3f);
            GIANT_CHECK_NEAR(whole->box_max.y, 3.2f, 2e-3f);
        }
    }
    GIANT_CHECK(recut == usize{1});
    // A scene from before pictures were kept holds its cut kits scaled: they stand as they are, and the same
    // cut is built with them again (here: cut while the file had no uvs, then the file given them).
    Fixture older;
    const std::string old_wall = MeshLibrary::normalize(path_to_utf8(older.folder / "Wall.glb"));
    write_box(older.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(older.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(older.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(older.folder)}, {"breakable", false}}).ok);
    GIANT_CHECK(older.run("build_walls", {{"set", "s"}, {"points", Json{at(0, 0, 0), at(10, 0, 0)}}}).ok);
    write_mapped(older.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
    const MeshLibrary::Loaded with_uvs = older.meshes.reload(old_wall);
    GIANT_CHECK(with_uvs.mesh != nullptr && with_uvs.mesh->has_uvs);
    const usize old_kits = older.state.scene.kits.size();
    GIANT_CHECK(older.run("build_walls", {{"set", "s"}, {"points", Json{at(0, 0, 20), at(10, 0, 20)}}}).ok);
    GIANT_CHECK(older.state.scene.kits.size() == old_kits);
    // (Another length is a new kit, stretched.)
    const ai::CommandResult newer = older.run("build_walls", {{"set", "s"}, {"points", Json{at(0, 0, 40), at(11, 0, 40)}}});
    GIANT_CHECK(newer.ok);
    usize new_stretched = 0;
    for (const world::Kit& k : older.state.scene.kits) {
        for (const world::KitPiece& p : k.pieces) new_stretched += MeshLibrary::stretched_name(p.mesh) ? usize{1} : usize{0};
    }
    GIANT_CHECK(new_stretched == usize{1});
    // A set whose files carry no picture is scaled, as it was.
    Fixture plain;
    write_box(plain.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(plain.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    write_box(plain.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(plain.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(plain.folder)}}).ok);
    GIANT_CHECK(plain.run("build_building", {{"set", "s"}, {"points", Json{at(0, 0, 0), at(10, 0, 0), at(10, 0, 8), at(0, 0, 8)}}, {"roof", "gable"}}).ok);
    for (const world::Kit& k : plain.state.scene.kits) {
        for (const world::KitPiece& p : k.pieces) GIANT_CHECK(p.mesh.find("#by=") == std::string::npos);
    }
}

GIANT_TEST("building pieces cut to fit stress: 200 odd-sized houses of a pictured set, their stretched meshes bounded and made once") {
    Fixture f;
    write_mapped(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 1.6f, 1.2f);
    write_mapped(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4}, true, 1.0f, 2.5f);
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"breakable", false}}).ok);
    const auto build_all = [&] {
        for (int i = 0; i < 200; ++i) {
            const double x = 40.0 * (i % 20), z = 40.0 * (i / 20);
            // (Sides in steps of a quarter metre: walls cut to sixteen lengths, roofs to as many spans.)
            const double wide = 6.0 + 0.25 * (i % 16), deep = 5.0 + 0.25 * ((i / 16) % 12);
            const Json rect = {at(x, 0, z), at(x + wide, 0, z), at(x + wide, 0, z + deep), at(x, 0, z + deep)};
            GIANT_CHECK(f.run("build_building", {{"set", "s"}, {"points", rect}, {"roof", i % 2 == 0 ? "gable" : "hip"}, {"pitch", 30.0 + 5.0 * (i % 4)}, {"floors", false}}).ok);
        }
    };
    build_all();
    std::unordered_set<std::string> stretched;
    usize cut_kits = 0, pieces = 0;
    for (const world::Kit& k : f.state.scene.kits) {
        if (k.name.find(" cut ") == std::string::npos) continue;
        ++cut_kits;
        for (const world::KitPiece& p : k.pieces) {
            const std::optional<MeshLibrary::Stretched> name = MeshLibrary::stretched_name(p.mesh);
            if (!name) continue;
            ++pieces;
            stretched.insert(p.mesh);
            const MeshLibrary::Mesh* mesh = f.meshes.find(p.mesh);
            GIANT_CHECK(mesh != nullptr && mesh->has_uvs);
            const Vec3 one{1.0f, 1.0f, 1.0f};
            GIANT_CHECK(p.transform.scale == one);
        }
    }
    const usize placed = f.state.scene.entities().size();
    std::printf("    200 odd-sized houses: %zu things placed, %zu cut kits, %zu stretched meshes (%zu pieces use them), %zu meshes in all\n", placed, cut_kits,
                stretched.size(), pieces, f.meshes.meshes().size());
    // One mesh a cut of a file (a kit's one piece), never one a placement; the same town again makes none more.
    GIANT_CHECK(!stretched.empty() && stretched.size() <= cut_kits);
    const usize meshes_before = f.meshes.meshes().size(), kits_before = f.state.scene.kits.size();
    build_all();
    GIANT_CHECK(f.meshes.meshes().size() == meshes_before && f.state.scene.kits.size() == kits_before);
}

GIANT_TEST("building sets stress: 200 roofs of a pictured set keep the picture's size on every cut gable, their meshes bounded") {
    Fixture f;
    write_mapped(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, 1.6f, 1.2f);
    write_mapped(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4}, true, 1.0f, 2.5f);
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const auto wall_u = [](double x, double) { return x / 1.6; };
    const auto wall_v = [](double, double y) { return -y / 1.2; };
    const auto near_u = [](double x, double) { return -x / 1.0; };
    const auto near_v = [](double, double z) { return (4.0 - z) / 2.5; };
    const auto far_u = [](double, double z) { return (4.0 + z) / 1.0; };
    const auto far_v = [](double x, double) { return (4.0 - x) / 2.5; };
    const auto build_all = [&] {
    for (int i = 0; i < 200; ++i) {
        const double x = 30.0 * (i % 20), z = 30.0 * (i / 20);
        const double wide = 4.0 * (1 + i % 3), deep = 4.0 * (1 + (i / 3) % 3);
        const Json rect = {at(x, 0, z), at(x + wide + 4.0, 0, z), at(x + wide + 4.0, 0, z + deep), at(x, 0, z + deep)};
        GIANT_CHECK(f.run("build_building", {{"set", "s"}, {"points", rect}, {"roof", i % 2 == 0 ? "gable" : "hip"}, {"pitch", 20.0 + 0.5 * (i % 60)}, {"floors", false}}).ok);
    }
    };
    build_all();
    std::unordered_set<std::string> meshes;
    usize cut_kits = 0;
    double worst = 0.0;
    for (const world::Kit& k : f.state.scene.kits) {
        const bool gable = k.name.starts_with("s: gable cut "), hip = k.name.starts_with("s: roof_hip cut ");
        if (!gable && !hip) continue;
        ++cut_kits;
        const Mapped cut = !hip ? mapped_by(k, false, wall_u, wall_v) : k.name.ends_with(" far") ? mapped_by(k, true, far_u, far_v) : mapped_by(k, true, near_u, near_v);
        GIANT_CHECK(cut.wedges > usize{0} && cut.mapped == cut.wedges && cut.scaled == usize{0});
        worst = std::max(worst, cut.worst);
        for (const world::KitPiece& p : k.pieces) meshes.insert(p.mesh);
    }
    std::printf("    200 roofs: %zu cut gable and hip kits of %zu wedge meshes, the picture off by %.5f of a repeat at most\n", cut_kits, meshes.size(), worst);
    GIANT_CHECK(cut_kits > usize{20} && worst < 4e-3);
    // Bounded by the roofs' kinds, not their number: 3 spans by 60 pitches of each roof at most (a handful of
    // 12-triangle meshes a kit), and the same 200 roofs again make no kit and no mesh more.
    GIANT_CHECK(cut_kits <= usize{600} && meshes.size() <= usize{3000});
    const usize kits_before = f.state.scene.kits.size();
    build_all();
    GIANT_CHECK(f.state.scene.kits.size() == kits_before);
    for (const world::Kit& k : f.state.scene.kits) {
        if (!k.name.starts_with("s: gable cut ") && !k.name.starts_with("s: roof_hip cut ")) continue;
        for (const world::KitPiece& p : k.pieces) GIANT_CHECK(meshes.contains(p.mesh));
    }
}

GIANT_TEST("building storeys and roofs: walls a storey apart, a floor on each, a gable over a rectangle, flat over others") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const Json rect = {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)};
    const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"storeys", 2}, {"overhang", 0}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["roof"] == "gable");
    const double top = 6.0;
    const double rise = 4.0 * std::tan(35.0 * 3.14159265358979323846 / 180.0);
    usize walls_low = 0, walls_high = 0, floors_low = 0, floors_high = 0, slabs = 0, rows = 0;
    std::vector<std::string> openings_low, openings_high;
    double highest = -1e9;
    KitBoxes boxes;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        const double y = e.transform.position.y;
        if (e.name == "window" || e.name == "door") (y < 2.9 ? openings_low : openings_high).push_back(e.name);
        if (e.name == "wall" && y < 2.9) ++walls_low;
        else if (e.name == "wall" && y < 5.9) ++walls_high;
        else if (e.name == "gable") {
            // A gable end: one true triangle across the span, from the walls' top to under the ridge, inside
            // the roof's slabs (0.2 m thick at 35 degrees: 0.244 m straight down).
            ++rows;
            GIANT_CHECK_NEAR(b->lo.y, top, 1e-3);
            GIANT_CHECK(b->hi.y < top + rise - 0.01 && b->hi.y > top + rise - 0.2 / std::cos(35.0 * 3.14159265358979323846 / 180.0) + 0.01);
            GIANT_CHECK_NEAR(b->lo.z, 0.0, 2e-3);
            GIANT_CHECK_NEAR(b->hi.z, 8.0, 2e-3);
            GIANT_CHECK(b->hi.x - b->lo.x < 0.21);
        } else if (e.name == "floor" && y < 2.9) {
            ++floors_low;
        } else if (e.name == "floor" && y < 5.9) {
            ++floors_high;
        } else if (e.name == "floor") {
            ++slabs; // the roof's slopes (no roof piece: its floors)
            GIANT_CHECK(b->lo.x > -1e-3 && b->hi.x < 12 + 1e-3);
            GIANT_CHECK(b->lo.z > -0.5 && b->hi.z < 8.5);
            highest = std::max(highest, b->hi.y);
        }
    }
    // Windows and a door by rule (by default): of each storey's 10 walls, the long sides' (3 each) middle ones
    // and both of each short side's (2 each), the ground's first long side's middle one a door.
    GIANT_CHECK(walls_low == usize{4} && walls_high == usize{4});
    GIANT_CHECK(openings_low.size() == usize{6} && openings_high.size() == usize{6});
    GIANT_CHECK(std::count(openings_low.begin(), openings_low.end(), "door") == 1);
    GIANT_CHECK(std::count(openings_high.begin(), openings_high.end(), "door") == 0);
    GIANT_CHECK(floors_low == usize{6} && floors_high == usize{5}); // (the tile over the stairs open)
    GIANT_CHECK(slabs == usize{3 * 2 * 2}); // 3 along, 2 down (the last cut), two slopes
    GIANT_CHECK(rows == usize{2}); // (no stepped rows of wall)
    // Its top lies inside the roof all the way: at any point across, between the slabs' underside and top.
    {
        const world::Kit* gable = nullptr;
        for (const world::Entity& e : f.state.scene.entities()) {
            if (e.name == "gable") gable = f.state.scene.find_kit(e.kit);
        }
        GIANT_CHECK(gable != nullptr && gable->breakable && gable->pieces.size() >= 6);
        // (Whole, it is drawn as its two halves; its columns only once it breaks.)
        if (gable != nullptr) {
            GIANT_CHECK(std::count_if(gable->pieces.begin(), gable->pieces.end(), [](const world::KitPiece& p) { return p.whole; }) == 2);
        }
        if (gable != nullptr) {
            const double slope = 35.0 * 3.14159265358979323846 / 180.0;
            for (const world::KitPiece& p : gable->pieces) {
                GIANT_CHECK(p.whole ? p.hull.empty() : p.hull.size() >= 6);
                const std::optional<MeshLibrary::Wedge> w = MeshLibrary::wedge_size(p.mesh);
                GIANT_CHECK(w.has_value());
                if (!w) continue;
                for (const auto& [x, high] : {std::pair{0.0, w->from}, std::pair{static_cast<double>(w->width), w->to}}) {
                    const double across = p.transform.position.x + x * static_cast<double>(p.transform.scale.x);
                    const double tall = static_cast<double>(high) * static_cast<double>(p.transform.scale.y);
                    const double roof_top = rise - std::abs(across - 4.0) * std::tan(slope);
                    GIANT_CHECK(tall < roof_top + 1e-4 && tall >= roof_top - 0.2 / std::cos(slope) - 2e-3);
                }
            }
        }
    }
    GIANT_CHECK_NEAR(highest, top + rise, 0.25); // (the ridge, within a slab's thickness turned)
    GIANT_CHECK(r.value["walls_cut"].get<usize>() == usize{0});
    // An L: flat on top; a gable asked over it is refused; none: no roof.
    const Json ell = {at(40, 0, 0), at(52, 0, 0), at(52, 0, 8), at(44, 0, 8), at(44, 0, 4), at(40, 0, 4)};
    const ai::CommandResult l = f.run("build_building", {{"set", "grey box"}, {"points", ell}});
    GIANT_CHECK(l.ok && l.value["roof"] == "flat");
    usize flat = 0;
    for (const Json& id : l.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        flat += e.name == "floor" && e.transform.position.y > 2.9;
    }
    GIANT_CHECK(flat == usize{5});
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", ell}, {"roof", "gable"}}).ok);
    const ai::CommandResult none = f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"roof", "none"}, {"floors", false}});
    GIANT_CHECK(none.ok && none.value["ids"].size() == usize{10 + 4});
    // Too big: refused, nothing placed.
    const Json wide = {at(0, 0, 100), at(400, 0, 100), at(400, 0, 500), at(0, 0, 500)};
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", wide}, {"storeys", 50}}).ok);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.entities().empty());
}

// The roof pieces of a built building as their tops' corners in the world: slabs (four corners) and hip
// triangles (three), by the whole piece each is drawn as. `over`: those at or over this height.
struct RoofTop {
    std::vector<DVec3> corners;
    double area = 0.0;
    std::string name;
};
std::vector<RoofTop> roof_tops(const world::Scene& scene, const Json& ids, double over) {
    std::vector<RoofTop> out;
    for (const Json& id : ids) {
        const world::Entity& e = *scene.find(id.get<world::EntityId>());
        if (e.transform.position.y < over - 1e-6 || (e.name != "floor" && e.name != "roof" && e.name != "roof_hip")) continue;
        const world::Kit* kit = scene.find_kit(e.kit);
        if (kit == nullptr) continue;
        for (const world::KitPiece& p : kit->pieces) {
            if (!p.whole) continue;
            RoofTop top;
            top.name = e.name;
            std::vector<Vec3> own; // the top's corners in the piece's own frame, before its scale
            if (p.shape == world::Shape::cube) {
                own = {{-0.5f, 0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}};
                top.area = static_cast<double>(p.transform.scale.x) * static_cast<double>(p.transform.scale.z);
            } else if (const std::optional<MeshLibrary::Wedge> w = MeshLibrary::wedge_size(p.mesh)) {
                // (On its side: the wedge's -z face is the top.)
                own = {{0.0f, 0.0f, -w->depth * 0.5f}, {w->width, 0.0f, -w->depth * 0.5f}, {0.0f, w->from, -w->depth * 0.5f}};
                top.area = 0.5 * static_cast<double>(w->width * p.transform.scale.x) * static_cast<double>(w->from * p.transform.scale.y);
            }
            for (const Vec3& c : own) {
                const Vec3 in_kit = rotate(p.transform.rotation, Vec3{c.x * p.transform.scale.x, c.y * p.transform.scale.y, c.z * p.transform.scale.z});
                const DVec3 at = p.transform.position + DVec3{static_cast<double>(in_kit.x), static_cast<double>(in_kit.y), static_cast<double>(in_kit.z)};
                const Vec3 turned = rotate(e.transform.rotation, Vec3{static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z)});
                top.corners.push_back(e.transform.position + DVec3{static_cast<double>(turned.x), static_cast<double>(turned.y), static_cast<double>(turned.z)});
            }
            out.push_back(std::move(top));
        }
    }
    return out;
}

GIANT_TEST("building roofs: a hip roof slopes all four sides, its pieces' tops on the slopes, meeting at the hips with no gap") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    GIANT_CHECK(f.state.scene.find_kit("grey box: roof_hip") != nullptr);
    struct House {
        double x0, a, b, pitch;
        int wind;
        double turned = 0.0; // degrees about its first corner
        int storeys = 1;
        double past = 0.0; // the roof's overhang
    };
    // A plain one, a square (a pyramid), off the module's grid, steep, shallow, wound the other way, long.
    const House houses[] = {{0, 12, 8, 35, 0}, {100, 8, 8, 35, 0}, {200, 13.3, 6.7, 35, 0}, {300, 12, 8, 60, 0},
                            {400, 12, 8, 12, 0}, {500, 12, 8, 35, 1}, {600, 8, 20, 40, 0}, {700, 4, 4, 45, 1},
                            {800, 12, 8, 5, 0}, {900, 12, 8, 75, 0}, {1000, 16, 8, 35, 1, 0.0, 3}, {1100, 12, 8, 35, 0, 33.0},
                            {1200, 9.5, 14.25, 27.3, 1, -117.0, 2}, {1300, 8.1, 8, 59.7, 0}, {1400, 20, 6, 30, 1, 64.0},
                            {1500, 12, 8, 35, 0, 0.0, 1, 0.4}, {1600, 13.3, 6.7, 25, 1, 21.0, 2, 1.0}, {1700, 8, 8, 45, 0, 0.0, 1, 0.55}};
    for (const House& h : houses) {
        // (Turned about its first corner; checked in its own frame, `local`.)
        const double turn = h.turned * 3.14159265358979323846 / 180.0;
        const auto world_point = [&](double x, double z) { return at(h.x0 + x * std::cos(turn) - z * std::sin(turn), 0, x * std::sin(turn) + z * std::cos(turn)); };
        const auto local = [&](const DVec3& p) {
            const double x = p.x - h.x0, z = p.z;
            return DVec3{h.x0 + x * std::cos(turn) + z * std::sin(turn), p.y, -x * std::sin(turn) + z * std::cos(turn)};
        };
        Json rect = {world_point(0, 0), world_point(h.a, 0), world_point(h.a, h.b), world_point(0, h.b)};
        if (h.wind == 1) rect = {rect[0], rect[3], rect[2], rect[1]};
        const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"roof", "hip"}, {"pitch", h.pitch}, {"storeys", h.storeys}, {"overhang", h.past}});
        GIANT_CHECK(r.ok);
        if (!r.ok) {
            std::printf("  %s\n", r.error.c_str());
            continue;
        }
        GIANT_CHECK(r.value["roof"] == "hip");
        const double slope = std::round(h.pitch * 2.0) * 0.5 * 3.14159265358979323846 / 180.0; // (to half a degree)
        const double half = std::min(h.a, h.b) * 0.5;
        const double walls = 3.0 * h.storeys;
        // The roof's height over a point: by how far inside the nearest side it is (outside: under the eave).
        const auto high = [&](const DVec3& p) {
            const double inside = std::min(std::min(p.x - h.x0, h.x0 + h.a - p.x), std::min(p.z, h.b - p.z));
            return walls + inside * std::tan(slope) + (h.past > 0.0 ? 0.1 * std::tan(slope) + 0.01 : 0.0); // (over the walls' outer edges)
        };
        std::vector<std::vector<DVec3>> tops;
        usize slabs = 0, triangles = 0;
        double area = 0.0, lowest = 1e9, highest = -1e9, farthest_out = 0.0;
        for (const Json& id : r.value["ids"]) GIANT_CHECK(f.state.scene.find(id.get<world::EntityId>())->name != "gable");
        for (const Json& id : r.value["ids"]) GIANT_CHECK(f.state.scene.find(id.get<world::EntityId>())->name != "roof_ridge");
        for (const RoofTop& top : roof_tops(f.state.scene, r.value["ids"], walls - 1.0)) {
            (top.name == "roof_hip" ? triangles : slabs) += 1;
            GIANT_CHECK(top.corners.size() == (top.name == "roof_hip" ? usize{3} : usize{4}));
            area += top.area;
            tops.emplace_back();
            for (const DVec3& world_corner : top.corners) {
                const DVec3 c = local(world_corner);
                tops.back().push_back(c);
                GIANT_CHECK_NEAR(c.y, high(c), 2e-3); // on its slope, each corner
                lowest = std::min(lowest, c.y);
                highest = std::max(highest, c.y);
                farthest_out = std::max(farthest_out, std::max(std::max(h.x0 - c.x, c.x - h.x0 - h.a), std::max(-c.z, c.z - h.b)));
            }
        }
        // To the ridge, and a little past the walls all round (an eave under a sixteenth of the module down the slope).
        GIANT_CHECK_NEAR(highest, high(DVec3{h.x0 + h.a * 0.5, 0.0, h.b * 0.5}), 2e-3);
        const double out_least = h.past > 0.0 ? 0.1 + std::min(h.past, 0.6 / std::tan(slope)) : 0.0; // (past the walls' faces)
        // (Where a whole step down the slope more would hang too low, up to a step less, but past the walls' faces.)
        const double less = h.past > 0.0 && 0.6 / std::tan(slope) < h.past + 0.25 * std::cos(slope) ? 0.25 * std::cos(slope) : 0.0;
        if (h.past > 0.0) GIANT_CHECK(farthest_out >= 0.1 - 1e-3);
        GIANT_CHECK(farthest_out > out_least - less - 1e-3 && farthest_out < out_least + 0.26);
        GIANT_CHECK(lowest < walls + 1e-3);
        if (h.past > 0.0) GIANT_CHECK(lowest > walls - 0.6 - 1e-3); // (no eave hangs over the windows)
        // Every spot of the roof is under one piece's top and no more: no gap, nothing doubled (spots within
        // 3 mm of a piece's edge aside: pieces meet there).
        usize spots = 0, bare = 0, doubled = 0;
        for (int i = 0; i < 61; ++i) {
            for (int j = 0; j < 61; ++j) {
                const double x = h.x0 - farthest_out + (h.a + 2.0 * farthest_out) * (i + 0.37) / 61.0;
                const double z = -farthest_out + (h.b + 2.0 * farthest_out) * (j + 0.61) / 61.0;
                usize over = 0;
                bool edge = false;
                for (const std::vector<DVec3>& t : tops) {
                    // (Inside a convex outline: on one side of every edge; its least distance to them.)
                    double least = 1e9;
                    double sign = 0.0;
                    bool inside = true;
                    for (usize k = 0; k < t.size(); ++k) {
                        const DVec3& p = t[k];
                        const DVec3& q = t[(k + 1) % t.size()];
                        const double ex = q.x - p.x, ez = q.z - p.z;
                        const double len = std::hypot(ex, ez);
                        if (len < 1e-9) continue;
                        const double side = (ex * (z - p.z) - ez * (x - p.x)) / len;
                        if (sign == 0.0) sign = side;
                        if (side * sign < 0.0) inside = false;
                        least = std::min(least, std::abs(side));
                    }
                    if (inside && least < 3e-3) edge = true;
                    if (inside) ++over;
                    // (Just outside an edge of it: also set aside.)
                    if (!inside && least < 3e-3) {
                        double lo_x = 1e9, hi_x = -1e9, lo_z = 1e9, hi_z = -1e9;
                        for (const DVec3& p : t) lo_x = std::min(lo_x, p.x), hi_x = std::max(hi_x, p.x), lo_z = std::min(lo_z, p.z), hi_z = std::max(hi_z, p.z);
                        if (x > lo_x - 3e-3 && x < hi_x + 3e-3 && z > lo_z - 3e-3 && z < hi_z + 3e-3) edge = true;
                    }
                }
                if (edge) continue;
                ++spots;
                bare += over == 0 ? usize{1} : usize{0};
                doubled += over > 1 ? usize{1} : usize{0};
            }
        }
        GIANT_CHECK(spots > usize{3000} && bare == usize{0} && doubled == usize{0});
        if (bare + doubled > 0) std::printf("    %.1f x %.1f: %zu spots bare, %zu doubled of %zu\n", h.a, h.b, bare, doubled, spots);
        // Their tops together are the whole roof, once: the footprint with its eave, over the pitch's cosine.
        const double roof_area = (h.a + 2.0 * farthest_out) * (h.b + 2.0 * farthest_out) / std::cos(slope);
        GIANT_CHECK_NEAR(area / roof_area, 1.0, 2e-3);
        GIANT_CHECK(triangles >= usize{8} && triangles % 8 == 0);
        // (A pyramid comes to a point: one spot at the top, the four slopes' triangles' tips.)
        if (std::abs(h.a - h.b) < 1e-9) {
            for (const std::vector<DVec3>& t : tops) {
                for (const DVec3& c : t) {
                    if (c.y > highest - 1e-3) GIANT_CHECK(std::abs(c.x - h.x0 - half) < 2e-3 && std::abs(c.z - half) < 2e-3);
                }
            }
        }
        std::printf("    %.1f x %.1f m at %.0f degrees: %zu slabs, %zu triangles, %.1f m2\n", h.a, h.b, h.pitch, slabs, triangles, area);
    }
    // Not on other outlines, nor with a set that has no hip triangle: said.
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 100), at(12, 0, 100), at(12, 0, 108), at(6, 0, 112), at(0, 0, 108)}}, {"roof", "hip"}}).ok);
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    GIANT_CHECK(f.run("make_building_set", {{"fill", false}, {"name", "art"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const ai::CommandResult none = f.run("build_building", {{"set", "art"}, {"points", {at(0, 0, 200), at(12, 0, 200), at(12, 0, 208), at(0, 0, 208)}}, {"roof", "hip"}});
    GIANT_CHECK(!none.ok && none.error.find("roof_hip") != std::string::npos);
    // Undo takes a hip-roofed house whole.
    const usize before = f.state.scene.entities().size();
    GIANT_CHECK(f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 300), at(12, 0, 300), at(12, 0, 308), at(0, 0, 308)}}, {"roof", "hip"}}).ok);
    GIANT_CHECK(f.commands.undo() && f.state.scene.entities().size() == before);
    GIANT_CHECK(f.commands.redo() && f.state.scene.entities().size() > before);
    // Too big for one step: said, nothing built.
    const usize whole = f.state.scene.entities().size();
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 1000), at(900, 0, 1000), at(900, 0, 1900), at(0, 0, 1900)}}, {"roof", "hip"}}).ok);
    GIANT_CHECK(f.state.scene.entities().size() == whole);
    // A grey box made before hip roofs (no hip piece): told how to get it; made anew it has it, its module kept.
    {
        Fixture old;
        GIANT_CHECK(old.run("make_grey_box_set", {{"width", 3.0}, {"height", 2.5}}).ok);
        std::erase_if(old.state.scene.building_sets.front().pieces, [](const world::BuildingPiece& p) { return p.role == BuildingRole::roof_hip; });
        std::erase_if(old.state.scene.kits, [](const world::Kit& k) { return k.name == "grey box: roof_hip"; });
        const Json outline = {at(0, 0, 0), at(9, 0, 0), at(9, 0, 6), at(0, 0, 6)};
        const ai::CommandResult told = old.run("build_building", {{"set", "grey box"}, {"points", outline}, {"roof", "hip"}});
        GIANT_CHECK(!told.ok && told.error.find("replace: true") != std::string::npos);
        const ai::CommandResult anew = old.run("make_grey_box_set", {{"replace", true}});
        GIANT_CHECK(anew.ok && anew.value["width"] == 3.0 && anew.value["height"] == 2.5);
        GIANT_CHECK(old.run("build_building", {{"set", "grey box"}, {"points", outline}, {"roof", "hip"}}).ok);
    }
    // Other modules, and a thick slab: the same roof.
    for (const auto& [w, t] : {std::pair{2.0, 0.1}, std::pair{6.0, 0.8}}) {
        Fixture other;
        GIANT_CHECK(other.run("make_grey_box_set", {{"width", w}, {"thickness", t}}).ok);
        const ai::CommandResult r = other.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(6 * w, 0, 0), at(6 * w, 0, 4 * w), at(0, 0, 4 * w)}}, {"roof", "hip"}, {"overhang", 2.0}});
        GIANT_CHECK(r.ok);
        if (!r.ok) continue;
        double area = 0.0, out = 0.0;
        const double steep = std::tan(35.0 * 3.14159265358979323846 / 180.0);
        for (const RoofTop& top : roof_tops(other.state.scene, r.value["ids"], 2.0)) {
            area += top.area;
            for (const DVec3& c : top.corners) {
                out = std::max(out, -c.z);
                const double inside = std::min(std::min(c.x, 6 * w - c.x), std::min(c.z, 4 * w - c.z));
                GIANT_CHECK_NEAR(c.y, 3.0 + inside * steep + t * 0.5 * steep + 0.01, 2e-3);
            }
        }
        // (Asked 2 m: half a module at most, and no more than hangs a fifth of a storey under the walls.)
        const double most = std::min(std::min(2.0, w * 0.5), 0.6 / steep);
        GIANT_CHECK(out > t * 0.5 + most - w / 16.0 && out < t * 0.5 + most + w / 16.0);
        GIANT_CHECK_NEAR(area / ((6 * w + 2 * out) * (4 * w + 2 * out) / std::cos(35.0 * 3.14159265358979323846 / 180.0)), 1.0, 2e-3);
    }
}

GIANT_TEST("building roofs: a gable roof reaches past the walls by itself, both ends and both eaves alike, whole over the house") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    struct House {
        double x0, a, b, pitch;
        std::optional<double> past; // none: the default
        double turned = 0.0;
        int wind = 0;
    };
    const House houses[] = {{0, 12, 8, 35, std::nullopt},   {100, 12, 8, 35, 0.0},      {200, 13.3, 6.7, 35, 0.4},      {300, 8, 20, 50, 1.0, 33.0},
                            {400, 12, 8, 75, 0.4},          {500, 12, 8, 5, 2.0, -70.0, 1}, {600, 4.4, 4, 45, 0.3, 0.0, 1}, {700, 12.2, 8, 35, 2.0},
                            {800, 15.9, 11.1, 28.7, 0.75, 111.0, 1}, {900, 12, 6.2, 35, std::nullopt}, {1000, 16, 8, 72, 0.05}};
    for (const House& h : houses) {
        const double turn = h.turned * 3.14159265358979323846 / 180.0;
        const auto world_point = [&](double x, double z) { return at(h.x0 + x * std::cos(turn) - z * std::sin(turn), 0, x * std::sin(turn) + z * std::cos(turn)); };
        Json rect = {world_point(0, 0), world_point(h.a, 0), world_point(h.a, h.b), world_point(0, h.b)};
        if (h.wind == 1) rect = {rect[0], rect[3], rect[2], rect[1]};
        Json args = {{"set", "grey box"}, {"points", rect}, {"roof", "gable"}, {"pitch", h.pitch}};
        if (h.past) args["overhang"] = *h.past;
        const ai::CommandResult r = f.run("build_building", args);
        GIANT_CHECK(r.ok);
        if (!r.ok) continue;
        const bool along_x = h.a >= h.b - 1e-9;
        const double length = along_x ? h.a : h.b, span = along_x ? h.b : h.a;
        const double slope = h.pitch * 3.14159265358979323846 / 180.0;
        // Each slab's top in the roof's own frame: `l` along the ridge, `s` across it, from the first corner.
        struct Slab {
            double l0 = 1e9, l1 = -1e9, s0 = 1e9, s1 = -1e9;
        };
        std::vector<Slab> slabs;
        const double asked = std::min(h.past.value_or(static_cast<double>(k_default_roof_overhang)), 2.0);
        // (Reaching past them it lies over the walls' outer top edges, 0.1 m out: a centimetre over, inside its slabs.)
        const double lift = asked > 0.0 ? 0.1 * std::tan(slope) + 0.01 : 0.0;
        double lowest = 1e9;
        double l0 = 1e9, l1 = -1e9, s0 = 1e9, s1 = -1e9;
        for (const RoofTop& top : roof_tops(f.state.scene, r.value["ids"], 3.0 - 0.7)) {
            Slab slab;
            GIANT_CHECK(top.corners.size() == usize{4});
            for (const DVec3& c : top.corners) {
                const double dx = c.x - h.x0;
                const double x = dx * std::cos(turn) + c.z * std::sin(turn), z = -dx * std::sin(turn) + c.z * std::cos(turn);
                const double l = along_x ? x : z, s = along_x ? z : x;
                GIANT_CHECK_NEAR(c.y, 3.0 + (span * 0.5 - std::abs(s - span * 0.5)) * std::tan(slope) + lift, 3e-3); // on its slope, past the walls too
                lowest = std::min(lowest, c.y);
                slab.l0 = std::min(slab.l0, l), slab.l1 = std::max(slab.l1, l), slab.s0 = std::min(slab.s0, s), slab.s1 = std::max(slab.s1, s);
            }
            l0 = std::min(l0, slab.l0), l1 = std::max(l1, slab.l1), s0 = std::min(s0, slab.s0), s1 = std::max(s1, slab.s1);
            slabs.push_back(slab);
        }
        const double eave = asked > 0.0 ? 0.1 + std::min(asked, 0.6 / std::tan(slope)) : 0.0;
        const double step = 0.25 * std::cos(slope);
        const bool steep = asked > 0.0 && 0.1 + 0.6 / std::tan(slope) < 0.1 + asked + step;
        // The eaves: alike, as far as asked and no more than the cut's step down the slope further.
        GIANT_CHECK_NEAR(-s0, s1 - span, 2e-3);
        GIANT_CHECK(-s0 > eave - (steep ? step : 0.0) - 2e-3 && -s0 < eave + step + 2e-3);
        if (asked > 0.0) GIANT_CHECK(-s0 >= 0.1 - 2e-3 && lowest > 3.0 - 0.6 - 2e-3); // past the walls' faces, not over the windows
        // The ends: alike where it reaches past them, as far as asked, the step shared.
        if (asked > 0.0) {
            GIANT_CHECK_NEAR(-l0, l1 - length, 2e-3);
            GIANT_CHECK(-l0 > asked + 0.1 - 2e-3 && -l0 < asked + 0.1 + 0.125 + 2e-3);
        }
        // One slab's top over every spot of it: none bare, none doubled.
        usize bare = 0, doubled = 0;
        for (int i = 0; i < 53; ++i) {
            for (int j = 0; j < 53; ++j) {
                const double l = l0 + (l1 - l0) * (i + 0.37) / 53.0, s = s0 + (s1 - s0) * (j + 0.61) / 53.0;
                usize over = 0;
                bool edge = false;
                for (const Slab& b : slabs) {
                    over += l > b.l0 && l < b.l1 && s > b.s0 && s < b.s1;
                    edge = edge || (l > b.l0 - 3e-3 && l < b.l1 + 3e-3 && s > b.s0 - 3e-3 && s < b.s1 + 3e-3 &&
                                    std::min({std::abs(l - b.l0), std::abs(l - b.l1), std::abs(s - b.s0), std::abs(s - b.s1)}) < 3e-3);
                }
                if (edge) continue;
                bare += over == 0 ? usize{1} : usize{0};
                doubled += over > 1 ? usize{1} : usize{0};
            }
        }
        GIANT_CHECK(bare == usize{0} && doubled == usize{0});
        // The gables stay in the walls' line.
        usize gables = 0;
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name != "gable") continue;
            ++gables;
            const double dx = e.transform.position.x - h.x0;
            const double x = dx * std::cos(turn) + e.transform.position.z * std::sin(turn), z = -dx * std::sin(turn) + e.transform.position.z * std::cos(turn);
            const double l = along_x ? x : z;
            GIANT_CHECK(std::abs(l) < 2e-3 || std::abs(l - length) < 2e-3);
            // Its slanting top inside the slabs from end to end: at its foot and at its peak.
            const world::Kit* kit = f.state.scene.find_kit(e.kit);
            GIANT_CHECK(kit != nullptr);
            double peak = 0.0;
            for (const world::KitPiece& p : kit->pieces) {
                if (const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh)) {
                    peak = std::max(peak, static_cast<double>(std::max(wedge->from, wedge->to) * p.transform.scale.y));
                }
            }
            const double ridge = span * 0.5 * std::tan(slope) + lift, deep = 0.2 / std::cos(slope);
            GIANT_CHECK(peak < ridge + 1e-3 && peak > ridge - deep - 2e-3 && lift < deep);
        }
        GIANT_CHECK(gables == usize{2});
        std::printf("    %.1f x %.1f m at %.0f degrees, %.2f asked: %.3f past the ends, %.3f past the eaves, %zu slabs\n", h.a, h.b, h.pitch, asked, -l0, -s0, slabs.size());
    }
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 300), at(12, 0, 300), at(12, 0, 308), at(0, 0, 308)}}, {"overhang", -0.1}}).ok);
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 300), at(12, 0, 300), at(12, 0, 308), at(0, 0, 308)}}, {"overhang", 2.5}}).ok);
    // The tool keeps it and says it.
    register_viewport_commands(f.commands, f.state);
    const ai::CommandResult t = f.run("set_viewport_tool", {{"build_overhang", 0.75}});
    GIANT_CHECK(t.ok && t.value["build_overhang"] == 0.75 && f.state.tool.build_overhang == 0.75f);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"build_overhang", 3.0}}).ok);
}

GIANT_TEST("building roofs stress: 300 hip roofs of many sizes and pitches build quickly and share their cut pieces") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const usize kits_before = f.state.scene.kits.size();
    usize pieces = 0;
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {
        const double x = i * 40.0;
        const double a = 8.0 + 4.0 * (i % 4), b = 8.0 + 4.0 * (i % 3);
        const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", {at(x, 0, 0), at(x + a, 0, 0), at(x + a, 0, b), at(x, 0, b)}},
                                                             {"roof", "hip"}, {"pitch", 20 + 5 * (i % 7)}, {"storeys", 1 + i % 3}});
        GIANT_CHECK(r.ok);
        if (r.ok) pieces += r.value["ids"].size();
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    const usize cuts = f.state.scene.kits.size() - kits_before;
    std::printf("    300 hip-roofed houses, %zu pieces in %.2f s; %zu cut kits\n", pieces, seconds, cuts);
    // (12 footprints at 7 pitches, shared by every house alike: under one to two houses, not one a house.)
    GIANT_CHECK(cuts < usize{150});
    const usize after_first = f.state.scene.kits.size();
    for (int i = 0; i < 84; ++i) {
        const double a = 8.0 + 4.0 * (i % 4), b = 8.0 + 4.0 * (i % 3);
        GIANT_CHECK(f.run("build_building", {{"set", "grey box"}, {"points", {at(i * 40.0, 0, 500), at(i * 40.0 + a, 0, 500), at(i * 40.0 + a, 0, 500 + b), at(i * 40.0, 0, 500 + b)}},
                                             {"roof", "hip"}, {"pitch", 20 + 5 * (i % 7)}})
                        .ok);
    }
    GIANT_CHECK(f.state.scene.kits.size() == after_first); // (the same houses again: no new kit)
}

GIANT_TEST("building roofs: a grey box given a mesh piece still has its gable fitted under the roof") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    // (One mesh piece more: no longer a grey box alone, its made gable still is.)
    Json pieces = Json::array();
    for (const world::BuildingPiece& p : f.state.scene.building_sets.front().pieces) {
        pieces.push_back({{"role", world::to_string(p.role)}, {"kit", p.kit}});
    }
    pieces.push_back({{"role", "trim"}, {"mesh", "@box/1000x100x100"}});
    GIANT_CHECK(f.run("set_building_set", {{"name", "grey box"}, {"pieces", pieces}}).ok);
    GIANT_CHECK(f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)}}, {"roof", "gable"}}).ok);
    const double rise = 4.0 * std::tan(35.0 * 3.14159265358979323846 / 180.0);
    usize gables = 0;
    KitBoxes boxes;
    for (const world::Entity& e : f.state.scene.entities()) {
        if (e.name != "gable") continue;
        ++gables;
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        if (b) GIANT_CHECK(b->hi.y < 3.0 + rise && b->hi.y > 3.0 + rise - 0.3);
    }
    GIANT_CHECK(gables == usize{2});
}

GIANT_TEST("building roofs: varied buildings share a few cut kits, gable and ridge pieces are used and raised, any winding") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    // Buildings of sizes in 10 cm steps and pitches from 25 to 55 degrees: the roofs' and gables' cuts are in
    // sixteenths of the module, so a second batch of new sizes makes next to no new cut kits. (Walls off
    // the module's grid are cut exactly to close: one cut a length.)
    usize gable_cuts = 0;
    const auto batch = [&](int from) {
        for (int i = from; i < from + 40; ++i) {
            const double x = i * 30.0;
            const double a = 8.0 + 0.1 * (i % 40) + 0.03 * (i / 40);
            const double b = 6.0 + 0.1 * (i % 7) + 0.03 * (i / 40);
            GIANT_CHECK(f.run("build_building", {{"set", "grey box"},
                                                 {"points", {at(x, 0, 0), at(x + a, 0, 0), at(x + a, 0, b), at(x, 0, b)}},
                                                 {"pitch", 25 + (i * 7) % 30},
                                                 {"storeys", 1 + i % 3}})
                            .ok);
        }
        usize roof_cuts = 0;
        gable_cuts = 0;
        for (const world::Kit& k : f.state.scene.kits) {
            if (k.name.find(" cut ") == std::string::npos) continue;
            gable_cuts += k.name.find("grey box: gable cut ") == 0 ? usize{1} : usize{0};
            const bool wall_run = k.name.find("grey box: wall cut ") == 0 && std::count(k.name.begin(), k.name.end(), ' ') == 4;
            roof_cuts += wall_run ? 0 : 1;
        }
        return roof_cuts;
    };
    const usize first = batch(0);
    const usize second = batch(40);
    std::printf("    roof and gable cut kits: %zu after 40 buildings, %zu after 80\n", first, second);
    // (Bounded by the sixteenths whatever the town: a slope's last column and row each one of 17 sizes,
    // so at most 17 x 17 corner cuts and 2 x 17 edge cuts; a gable end one cut a span and rise, shared by
    // buildings as wide and as steep.)
    GIANT_CHECK(second < usize{17 * 17 + 2 * 17 + 64});
    GIANT_CHECK(second - first < first);
    // A gable's cut is one a span and a 32nd of its height: the same 20 buildings at 300 pitches between 25
    // and 55 degrees (not whole degrees) share a few gable cuts a span, not one a building.
    const usize gables_before = gable_cuts;
    for (int i = 0; i < 300; ++i) {
        const double x = 3000.0 + i * 30.0;
        const double a = 8.0 + 4.0 * (i % 2);
        GIANT_CHECK(f.run("build_building", {{"set", "grey box"},
                                             {"points", {at(x, 0, 0), at(x + a + 4.0, 0, 0), at(x + a + 4.0, 0, a), at(x, 0, a)}},
                                             {"pitch", 25.0 + 0.1 * i}})
                        .ok);
    }
    gable_cuts = 0;
    for (const world::Kit& k : f.state.scene.kits) gable_cuts += k.name.find("grey box: gable cut ") == 0 ? usize{1} : usize{0};
    std::printf("    gable cut kits: %zu before, %zu after 300 roofs of 2 spans at 300 pitches\n", gables_before, gable_cuts);
    GIANT_CHECK(gable_cuts - gables_before < usize{2 * 3 * 32});
    GIANT_CHECK(gable_cuts - gables_before < usize{150});
    // A set with gable and ridge pieces (meshes): one gable each end, raised to the rise; a ridge along the top.
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Gable.glb", {0, 0, -0.1f}, {4, 2, 0.1f});
    write_box(f.folder / "Roof_Ridge.glb", {0, 0, -0.2f}, {4, 0.3f, 0.2f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "m"}, {"folder", path_to_utf8(f.folder)}}).ok);
    for (const bool clockwise : {false, true}) {
        Json rect = clockwise ? Json{at(0, 0, 100), at(0, 0, 108), at(12, 0, 108), at(12, 0, 100)}
                              : Json{at(0, 0, 100), at(12, 0, 100), at(12, 0, 108), at(0, 0, 108)};
        const ai::CommandResult r = f.run("build_building", {{"set", "m"}, {"points", rect}, {"pitch", 45}, {"overhang", clockwise ? 0.4 : 0.0}});
        GIANT_CHECK(r.ok && r.value["roof"] == "gable");
        usize gables = 0, ridges = 0;
        double ridge_from = 1e9, ridge_to = -1e9;
        KitBoxes boxes;
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name == "gable") {
                ++gables;
                const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
                GIANT_CHECK(b.has_value());
                GIANT_CHECK_NEAR(b->hi.y - b->lo.y, 4.0, 1e-3); // (rise: half of 8 m at 45 degrees)
                GIANT_CHECK_NEAR(b->lo.y, 3.0, 1e-3);
            }
            if (e.name == "roof_ridge") {
                ++ridges;
                GIANT_CHECK_NEAR(e.transform.position.y, clockwise ? 7.0 + 0.1 + 0.01 : 7.0, 1e-6);
                const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
                GIANT_CHECK(b.has_value());
                ridge_from = std::min(ridge_from, b->lo.x), ridge_to = std::max(ridge_to, b->hi.x);
                GIANT_CHECK_NEAR(e.transform.position.z, 104.0, 1e-6);
            }
        }
        GIANT_CHECK(gables == usize{2} && ridges == (clockwise ? usize{4} : usize{3})); // (12 m, and past both ends)
        GIANT_CHECK_NEAR(-ridge_from, ridge_to - 12.0, 2e-3);
        GIANT_CHECK(-ridge_from > (clockwise ? 0.5 : 0.0) - 2e-3);
    }
}

GIANT_TEST("building sets: a file named as a wall but not the module's size is left out and said, a half-wide one a half wall") {
    Fixture f;
    for (const char* name : {"Wall_A.glb", "Wall_B.glb", "Wall_Window.glb"}) write_box(f.folder / name, {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Panel_Crate.glb", {0, 0, 0}, {1, 1, 1});
    write_box(f.folder / "Wall_D.glb", {0, 0, -0.1f}, {2, 3, 0.1f});
    write_box(f.folder / "Wall_Door_Tall.glb", {0, 0, -0.1f}, {4, 9, 0.1f});
    const ai::CommandResult r = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK_NEAR(r.value["width"].get<double>(), 4.0, 1e-3);
    usize walls = 0, halves = 0;
    for (const Json& p : r.value["pieces"]) {
        const std::string mesh = p["mesh"].get<std::string>();
        GIANT_CHECK(mesh.find("Panel_Crate") == std::string::npos && mesh.find("Door_Tall") == std::string::npos);
        if (p["role"] == "wall") ++walls;
        if (p["role"] == "half_wall") {
            ++halves;
            GIANT_CHECK(mesh.find("Wall_D") != std::string::npos);
        }
    }
    GIANT_CHECK(walls == usize{2} && halves == usize{1});
    GIANT_CHECK(r.value["misfits"].size() == usize{2});
    for (const Json& m : r.value["misfits"]) GIANT_CHECK(m["why"].get<std::string>().find("% of the module wide") != std::string::npos);
    // By hand it is what it is told to be, whatever its size.
    const ai::CommandResult by_hand = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}, {"replace", true},
                                                                  {"roles", {{"Panel_Crate.glb", "wall"}}}});
    GIANT_CHECK(by_hand.ok && by_hand.value["misfits"].size() == usize{1});
    // Two wall files of two sizes: neither is the odd one.
    Fixture two;
    write_box(two.folder / "Wall_A.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(two.folder / "Wall_B.glb", {0, 0, -0.1f}, {1, 3, 0.1f});
    const ai::CommandResult both = two.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(two.folder)}, {"fill", false}});
    GIANT_CHECK(both.ok && !both.value.contains("misfits") && both.value["pieces"].size() == usize{2});
}

GIANT_TEST("building sets: a folder with no gable and no hip piece gets them made, its gable ends true triangles, undoable") {
    BreakFixture f;
    // (The fixture's set "art": walls, a window, a door and a floor from files; no gable. A roof slab with them.)
    write_boxes(f.folder / "Roof.glb", {{{0, -0.15f, 0}, {4, 0, 4}}});
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}}).ok);
    const world::BuildingSet* art = nullptr;
    for (const world::BuildingSet& s : f.state.scene.building_sets) {
        if (s.name == "art") art = &s;
    }
    GIANT_CHECK(art != nullptr);
    usize gables = 0, hips = 0;
    for (const world::BuildingPiece& p : art->pieces) {
        if (p.role == BuildingRole::gable) {
            ++gables;
            GIANT_CHECK(p.mesh.empty() && p.kit == "art: gable");
        }
        if (p.role == BuildingRole::roof_hip) {
            ++hips;
            GIANT_CHECK(p.mesh.empty() && p.kit == "art: roof_hip");
        }
    }
    GIANT_CHECK(gables == usize{1} && hips == usize{1});
    const world::Kit* gable = f.state.scene.find_kit("art: gable");
    GIANT_CHECK(gable != nullptr && f.state.scene.find_kit("art: roof_hip") != nullptr);
    GIANT_CHECK(gable->breakable && gable->pieces.size() >= 3 && gable->pieces[0].whole);
    // A gabled house of it: two gable pieces, no rows of cut wall over the walls' top, each gable's box the
    // span wide and up to the roof.
    const double w = static_cast<double>(art->width);
    const double h = static_cast<double>(art->height);
    const Json rect = {at(0, 0, 0), at(w * 3, 0, 0), at(w * 3, 0, w * 2), at(0, 0, w * 2)};
    const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", rect}, {"roof", "gable"}, {"pitch", 40}});
    GIANT_CHECK(r.ok);
    usize placed = 0;
    KitBoxes boxes;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name == "wall") GIANT_CHECK(e.transform.position.y < h - 1e-3); // (no stepped rows over the top)
        if (e.name != "gable") continue;
        ++placed;
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        GIANT_CHECK_NEAR(b->lo.y, h, 1e-3);
        const double rise = w * std::tan(40.0 * 3.14159265358979323846 / 180.0);
        GIANT_CHECK(b->hi.y - b->lo.y > rise * 0.8 && b->hi.y - b->lo.y <= rise + static_cast<double>(art->thickness) * 0.5 * rise / w + 0.011); // (as the roof covers the walls' outer edges)
        GIANT_CHECK_NEAR(std::max(b->hi.x - b->lo.x, b->hi.z - b->lo.z), w * 2, 1e-3);
    }
    GIANT_CHECK(placed == usize{2});
    // ...and a hip roof, which needs the triangle.
    const Json far_rect = {at(40, 0, 0), at(40 + w * 3, 0, 0), at(40 + w * 3, 0, w * 2), at(40, 0, w * 2)};
    GIANT_CHECK(f.run("build_building", {{"set", "art"}, {"points", far_rect}, {"roof", "hip"}}).ok);
    // Made again without: the pieces go, their kits stay for what stands. Undo brings the set's back.
    const ai::CommandResult bare = f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}, {"replace", true}});
    GIANT_CHECK(bare.ok && bare.value["made"].empty());
    for (const Json& p : bare.value["pieces"]) GIANT_CHECK(p["role"] != "gable" && p["role"] != "roof_hip");
    GIANT_CHECK(f.state.scene.find_kit("art: gable") != nullptr);
    // Made again with: the same kits are the set's own again (not refused as another's).
    const ai::CommandResult again = f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}});
    GIANT_CHECK(again.ok && again.value["made"].size() == usize{2});
    // (Buildings stand with the first gable and its cuts: the new one is numbered on beside it, theirs unchanged.)
    const world::Kit first = *f.state.scene.find_kit("art: gable");
    bool numbered = false;
    for (const Json& p : again.value["pieces"]) numbered = numbered || (p["role"] == "gable" && p.value("kit", std::string()) == "art: gable 2");
    GIANT_CHECK(numbered && f.state.scene.find_kit("art: gable 2") != nullptr);
    GIANT_CHECK(*f.state.scene.find_kit("art: gable") == first);
    GIANT_CHECK(f.run("build_building", {{"set", "art"}, {"points", Json{at(80, 0, 0), at(80 + w * 3, 0, 0), at(80 + w * 3, 0, w * 2), at(80, 0, w * 2)}}, {"roof", "gable"}, {"pitch", 40}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    GIANT_CHECK(f.state.scene.find_kit("art: gable 2") == nullptr && f.state.scene.find_kit("art: gable") != nullptr);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.find_kit("art: gable 2") != nullptr);
}

GIANT_TEST("building sets: made pieces come and go with undo, keep to a name's length, follow the module, fit under a thin roof") {
    Fixture f;
    const std::string name(128, 'n');
    write_box(f.folder / "Wall.glb", {0, 0, -0.15f}, {4, 3, 0.15f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof.glb", {0, -0.05f, 0}, {4, 0, 4}); // (thin tiles on thick walls)
    const ai::CommandResult r = f.run("make_building_set", {{"name", name}, {"folder", path_to_utf8(f.folder)}});
    GIANT_CHECK(r.ok && r.value["made"].size() == usize{2} && !r.value.contains("not_made"));
    GIANT_CHECK(f.state.scene.kits.size() == usize{2});
    std::string gable;
    for (const world::Kit& k : f.state.scene.kits) {
        GIANT_CHECK(k.name.size() <= world::k_max_name_bytes && k.breakable);
        if (k.name.ends_with(": gable")) gable = k.name;
    }
    GIANT_CHECK(!gable.empty());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.kits.empty() && f.state.scene.building_sets.empty());
    GIANT_CHECK(f.run("redo").ok && f.state.scene.kits.size() == usize{2} && f.state.scene.building_sets.size() == usize{1});
    const auto kit_wide = [&](const std::string& kit) {
        float wide = 0.0f;
        for (const world::KitPiece& p : f.state.scene.find_kit(kit)->pieces) wide = std::max(wide, static_cast<float>(p.transform.position.x));
        return wide;
    };
    // Nothing stands with it: a new module changes the kit under its name; not breakable, the kit is not either.
    GIANT_CHECK(f.run("set_building_set", {{"name", name}, {"width", 6.0}, {"breakable", false}}).ok);
    GIANT_CHECK(f.state.scene.kits.size() == usize{2} && kit_wide(gable) > 4.5f && !f.state.scene.find_kit(gable)->breakable);
    GIANT_CHECK(f.run("undo").ok && kit_wide(gable) < 4.0f && f.state.scene.find_kit(gable)->breakable);
    // A gabled house: its gables' tops inside the thin roof (not a wall's thickness under its top).
    const double pitch = 35.0;
    const double rise = 4.0 * std::tan(pitch * 3.14159265358979323846 / 180.0);
    const double thin = 0.05 / std::cos(pitch * 3.14159265358979323846 / 180.0);
    const ai::CommandResult house = f.run("build_building", {{"set", name}, {"points", Json{at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)}}, {"roof", "gable"}, {"pitch", pitch}});
    GIANT_CHECK(house.ok);
    usize gables = 0;
    KitBoxes boxes;
    for (const Json& id : house.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "gable") continue;
        ++gables;
        const std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, e, &boxes);
        GIANT_CHECK(b.has_value());
        GIANT_CHECK(b->hi.y >= 3.0 + rise - thin - 1e-3 && b->hi.y <= 3.0 + rise + 1e-3);
    }
    GIANT_CHECK(gables == usize{2});
    // Now buildings stand with it: a new module makes a second kit beside it and leaves theirs alone.
    const world::Kit stood = *f.state.scene.find_kit(gable);
    GIANT_CHECK(f.run("set_building_set", {{"name", name}, {"width", 6.0}}).ok);
    GIANT_CHECK(*f.state.scene.find_kit(gable) == stood);
    std::string second;
    for (const world::BuildingPiece& p : f.state.scene.building_sets[0].pieces) {
        if (p.role == BuildingRole::gable) second = p.kit;
    }
    GIANT_CHECK(second != gable && second.size() <= world::k_max_name_bytes && kit_wide(second) > 4.5f);
    // (The scene with its long names saves and loads.)
    const std::string problem = world::building_set_problem(f.state.scene.building_sets[0]);
    GIANT_CHECK(problem.empty());
}

GIANT_TEST("building sets: a made hip triangle is as thick as the slabs it lies among, near and far end, cut or whole") {
    struct Case {
        const char* what;
        float roof, floor; // the files' thickness (0: no such file)
        double expect;
    };
    // (Tiles thinner and thicker than the 0.2 m walls, sheets with next to no thickness and none, no roof file: the
    // floor's, a "roof" as tall as a storey: not a slab, the walls'.)
    for (const Case& c : {Case{"thin tiles", 0.15f, 0.2f, 0.15}, Case{"thick thatch", 0.45f, 0.2f, 0.45}, Case{"a sheet", 0.004f, 0.2f, 0.01},
                          Case{"next to none", 0.0002f, 0.2f, 0.01},
                          Case{"floors for a roof", 0.0f, 0.12f, 0.12}, Case{"no slab", 2.9f, 0.2f, 0.2}}) {
        Fixture f;
        write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
        write_box(f.folder / "Floor.glb", {0, -c.floor, 0}, {4, 0, 4});
        if (c.roof > 0.0f) write_box(f.folder / "Roof.glb", {0, -c.roof, 0}, {4, 0, 4});
        GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}}).ok);
        const world::Kit* kit = f.state.scene.find_kit("art: roof_hip");
        GIANT_CHECK(kit != nullptr);
        if (kit == nullptr) continue;
        std::printf("  %s\n", c.what);
        // Whole and in strips: from the slabs' top (0) down its thickness; a strip's solid shape as thick.
        for (const world::KitPiece& p : kit->pieces) {
            const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
            GIANT_CHECK(wedge.has_value());
            if (!wedge) continue;
            GIANT_CHECK_NEAR(static_cast<double>(wedge->depth), c.expect, 1e-6);
            GIANT_CHECK_NEAR(p.transform.position.y, -c.expect * 0.5, 1e-6);
            for (const Vec3& h : p.hull) GIANT_CHECK_NEAR(std::abs(static_cast<double>(h.z)), c.expect * 0.5, 1e-6);
        }
        // The gable's still as thick as the walls.
        for (const world::KitPiece& p : f.state.scene.find_kit("art: gable")->pieces) GIANT_CHECK_NEAR(static_cast<double>(MeshLibrary::wedge_size(p.mesh)->depth), 0.2, 1e-6);
        // Built: every hip triangle as deep under its top as that, each cut size, near and far end.
        const ai::CommandResult house = f.run("build_building", {{"set", "art"}, {"points", {at(0, 0, 0), at(13.3, 0, 0), at(13.3, 0, 7.1), at(0, 0, 7.1)}}, {"roof", "hip"}});
        GIANT_CHECK(house.ok);
        if (!house.ok) continue;
        usize triangles = 0;
        for (const Json& id : house.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name != "roof_hip") continue;
            ++triangles;
            for (const world::KitPiece& p : f.state.scene.find_kit(e.kit)->pieces) {
                const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
                GIANT_CHECK(wedge.has_value());
                if (wedge) GIANT_CHECK_NEAR(p.transform.position.y - static_cast<double>(wedge->depth * p.transform.scale.z) * 0.5, -c.expect, 1e-5);
            }
        }
        GIANT_CHECK(triangles >= usize{8});
    }
}

GIANT_TEST("building sets: a made hip triangle takes the thinnest roof file laid, keeps to it when made anew, in play too, picture or not") {
    const auto depth = [](const Fixture& f, const std::string& name) {
        const world::Kit* kit = f.state.scene.find_kit(name);
        GIANT_CHECK(kit != nullptr && !kit->pieces.empty());
        if (kit == nullptr || kit->pieces.empty()) return 0.0;
        double least = 1e9, most = 0.0;
        for (const world::KitPiece& p : kit->pieces) {
            const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
            GIANT_CHECK(wedge.has_value());
            if (!wedge) continue;
            const double deep = static_cast<double>(wedge->depth * p.transform.scale.z);
            GIANT_CHECK_NEAR(p.transform.position.y, -deep * 0.5, 1e-5);
            least = std::min(least, deep);
            most = std::max(most, deep);
        }
        GIANT_CHECK_NEAR(least, most, 1e-6);
        return most;
    };
    BreakFixture f;
    std::error_code gone;
    for (const char* file : {"Wall_Window.glb", "Wall_Door.glb"}) fs::remove(f.folder / file, gone);
    const auto make = [&] { return f.run("make_building_set", {{"name", "tiled"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}}); };
    // Three roof files, the thinnest neither first nor last by name.
    write_mapped(f.folder / "Roof_A.glb", {0, -0.3f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    write_mapped(f.folder / "Roof_B.glb", {0, -0.12f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    write_mapped(f.folder / "Roof_C.glb", {0, -0.16f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    GIANT_CHECK(make().ok);
    GIANT_CHECK_NEAR(depth(f, "tiled: roof_hip"), 0.12, 1e-6);
    // Nothing stands with it: a new module keeps the thickness, and so does one given while a game plays.
    GIANT_CHECK(f.run("set_building_set", {{"name", "tiled"}, {"width", 5.0}}).ok);
    GIANT_CHECK_NEAR(depth(f, "tiled: roof_hip"), 0.12, 1e-6);
    GIANT_CHECK(f.play.start(f.state.scene, f.state.camera, f.state.scene_generation) && f.play.playing());
    GIANT_CHECK(f.run("set_building_set", {{"name", "tiled"}, {"width", 4.0}}).ok);
    f.play.stop(f.state.camera);
    GIANT_CHECK_NEAR(depth(f, "tiled: roof_hip"), 0.12, 1e-6);
    // The thinnest weighed 0 is never laid: the next.
    Json pieces = Json::array();
    for (const world::BuildingSet& s : f.state.scene.building_sets) {
        if (s.name != "tiled") continue;
        for (const world::BuildingPiece& p : s.pieces) {
            Json one = {{"role", std::string(world::to_string(p.role))}, {"weight", p.mesh.find("Roof_B") != std::string::npos ? 0.0 : 1.0}};
            one[p.mesh.empty() ? "kit" : "mesh"] = p.mesh.empty() ? p.kit : p.mesh;
            pieces.push_back(one);
        }
    }
    GIANT_CHECK(f.run("set_building_set", {{"name", "tiled"}, {"pieces", pieces}, {"width", 4.5}}).ok);
    GIANT_CHECK_NEAR(depth(f, "tiled: roof_hip"), 0.16, 1e-6);
    GIANT_CHECK(f.run("undo").ok);
    // Made again and built: each cut triangle, made anew with its picture, is as deep, the far ends' too.
    GIANT_CHECK(make().ok);
    const ai::CommandResult house = f.run("build_building", {{"set", "tiled"}, {"points", {at(0, 0, 0), at(13.3, 0, 0), at(13.3, 0, 7.1), at(0, 0, 7.1)}}, {"roof", "hip"}});
    GIANT_CHECK(house.ok);
    if (!house.ok) return;
    std::set<std::string> kits;
    usize far_ends = 0;
    for (const Json& id : house.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "roof_hip" || !kits.insert(e.kit).second) continue;
        far_ends += e.kit.ends_with(" far") ? usize{1} : usize{0};
        GIANT_CHECK_NEAR(depth(f, e.kit), 0.12, 2e-3);
    }
    GIANT_CHECK(kits.size() >= 2 && far_ends >= 1);
    // The files thinner now: the set made again has its triangle beside the one the house stands with, which stays.
    const world::Kit stands = *f.state.scene.find_kit("tiled: roof_hip");
    for (const char* file : {"Roof_A.glb", "Roof_B.glb", "Roof_C.glb"}) fs::remove(f.folder / file, gone);
    write_mapped(f.folder / "Roof_D.glb", {0, -0.08f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    GIANT_CHECK(make().ok);
    GIANT_CHECK(*f.state.scene.find_kit("tiled: roof_hip") == stands);
    GIANT_CHECK_NEAR(depth(f, "tiled: roof_hip 2"), 0.08, 1e-6);
}

GIANT_TEST("building sets: misfits are judged by the walls and the module given, half walls checked, the walls never all dropped") {
    const auto roles_of = [](const ai::CommandResult& r, const char* role) {
        usize n = 0;
        for (const Json& p : r.value["pieces"]) n += p["role"] == role ? usize{1} : usize{0};
        return n;
    };
    const auto misfits_of = [](const ai::CommandResult& r) { return r.value.contains("misfits") ? r.value["misfits"].size() : usize{0}; };
    {
        // Narrow windows and doors outnumber the walls: the module is the walls', which stay.
        Fixture f;
        for (const char* n : {"Wall_A.glb", "Wall_B.glb", "Wall_C.glb"}) write_box(f.folder / n, {0, 0, -0.1f}, {4, 3, 0.1f});
        for (const char* n : {"Window_A.glb", "Window_B.glb", "Window_C.glb", "Window_D.glb", "Window_E.glb", "Door_A.glb", "Door_B.glb"}) {
            write_box(f.folder / n, {0, 0, -0.1f}, {2, 3, 0.1f});
        }
        const ai::CommandResult r = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK_NEAR(r.value["width"].get<double>(), 4.0, 1e-3);
        GIANT_CHECK(roles_of(r, "wall") == usize{3} && misfits_of(r) == usize{7});
        GIANT_CHECK(r.value["misfits"][0]["why"].get<std::string>().starts_with("a door by its name") ||
                    r.value["misfits"][0]["why"].get<std::string>().starts_with("a window by its name"));
    }
    {
        // The module given by hand is what counts, with all three given too.
        Fixture f;
        for (const char* n : {"Wall_A.glb", "Wall_B.glb", "Wall_C.glb"}) write_box(f.folder / n, {0, 0, -0.1f}, {4, 3, 0.1f});
        for (const char* n : {"Wall_D.glb", "Wall_E.glb", "Wall_F.glb"}) write_box(f.folder / n, {0, 0, -0.1f}, {2, 3, 0.1f});
        write_box(f.folder / "Panel_Crate.glb", {0, 0, 0}, {1, 1, 1});
        const ai::CommandResult narrow = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}, {"width", 2.0}});
        GIANT_CHECK(narrow.ok && roles_of(narrow, "wall") == usize{3} && roles_of(narrow, "half_wall") == usize{0} && misfits_of(narrow) == usize{4});
        for (const Json& p : narrow.value["pieces"]) GIANT_CHECK(p["mesh"].get<std::string>().find("Wall_A") == std::string::npos);
        const ai::CommandResult given = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}, {"replace", true},
                                                                    {"width", 4.0}, {"height", 3.0}, {"thickness", 0.2}});
        GIANT_CHECK(given.ok && roles_of(given, "wall") == usize{3} && roles_of(given, "half_wall") == usize{3} && misfits_of(given) == usize{1});
    }
    {
        // Named as half walls: a module wide it is a wall, a low one is left out, half as wide it stays. Heights:
        // 90% of a storey stays, 60% (it would leave a gap over it) is left out.
        Fixture f;
        for (const char* n : {"Wall_A.glb", "Wall_B.glb", "Wall_C.glb"}) write_box(f.folder / n, {0, 0, -0.1f}, {4, 3, 0.1f});
        write_box(f.folder / "Wall_Short_A.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
        write_box(f.folder / "Wall_Small_B.glb", {0, 0, -0.1f}, {4, 1, 0.1f});
        write_box(f.folder / "Wall_Half_C.glb", {0, 0, -0.1f}, {2, 3, 0.1f});
        write_box(f.folder / "Wall_G.glb", {0, 0, -0.1f}, {4, 2.7f, 0.1f});
        write_box(f.folder / "Wall_H.glb", {0, 0, -0.1f}, {4, 1.8f, 0.1f});
        const ai::CommandResult r = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}});
        GIANT_CHECK(r.ok && roles_of(r, "wall") == usize{5} && roles_of(r, "half_wall") == usize{1} && misfits_of(r) == usize{2});
        for (const Json& m : r.value["misfits"]) {
            const std::string file = m["file"].get<std::string>();
            GIANT_CHECK(file.find("Wall_Small_B") != std::string::npos || file.find("Wall_H") != std::string::npos);
        }
    }
    {
        // Every wall off the given module: the names are trusted, the set keeps its walls.
        Fixture f;
        for (const char* n : {"Wall_A.glb", "Wall_B.glb", "Wall_C.glb"}) write_box(f.folder / n, {0, 0, -0.1f}, {4, 3, 0.1f});
        const ai::CommandResult r = f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}, {"fill", false}, {"width", 9.0}});
        GIANT_CHECK(r.ok && roles_of(r, "wall") == usize{3} && misfits_of(r) == usize{0});
    }
}

GIANT_TEST("building sets stress: 30 folders of 60 files of any name and size sort the same twice, lose no file, keep a wall, undo whole") {
    const char* words[] = {"Wall", "Wall_Window", "Wall_Door", "Wall_Half", "Wall_Short", "Panel", "Floor", "Roof", "Corner", "Stairs", "Crate", "Gable", "Trim"};
    const float sizes[] = {0.5f, 1.0f, 2.0f, 3.0f, 3.4f, 4.0f, 4.5f, 8.0f};
    u32 seed = 12345u;
    const auto next = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) & 0xffffu;
    };
    usize misfits_seen = 0, made_seen = 0;
    for (int round = 0; round < 30; ++round) {
        Fixture f;
        usize files = 0;
        for (int i = 0; i < 60; ++i) {
            const std::string name = std::string(words[next() % 13]) + "_" + std::to_string(i) + ".glb";
            const float wide = sizes[next() % 8], high = sizes[next() % 8];
            write_box(f.folder / name, {0, 0, -0.1f}, {wide, high, 0.1f});
            ++files;
        }
        Json args = {{"name", "s"}, {"folder", path_to_utf8(f.folder)}};
        if (round % 3 == 1) args["width"] = 4.0;
        if (round % 5 == 2) args["fill"] = false;
        const ai::CommandResult a = f.run("make_building_set", args);
        GIANT_CHECK(a.ok);
        const std::vector<world::Kit> kits = f.state.scene.kits;
        const std::vector<world::BuildingSet> sets = f.state.scene.building_sets;
        usize from_files = 0, walls = 0;
        std::unordered_set<std::string> seen;
        for (const Json& p : a.value["pieces"]) {
            if (!p.contains("mesh") || p["mesh"].get<std::string>().empty()) continue;
            ++from_files;
            GIANT_CHECK(seen.insert(p["mesh"].get<std::string>()).second);
            walls += p["role"] == "wall" ? usize{1} : usize{0};
        }
        const usize misfits = a.value.contains("misfits") ? a.value["misfits"].size() : usize{0};
        GIANT_CHECK(from_files + misfits + a.value["unsorted"].size() == files);
        GIANT_CHECK(walls > usize{0});
        GIANT_CHECK(world::building_set_problem(sets[0]).empty());
        misfits_seen += misfits;
        made_seen += a.value["made"].size();
        // Undone: nothing left. Made again: the same set and kits.
        GIANT_CHECK(f.run("undo").ok && f.state.scene.kits.empty() && f.state.scene.building_sets.empty());
        GIANT_CHECK(f.run("redo").ok && f.state.scene.kits == kits && f.state.scene.building_sets == sets);
        args["replace"] = true;
        const ai::CommandResult b = f.run("make_building_set", args);
        GIANT_CHECK(b.ok && b.value == a.value && f.state.scene.kits == kits && f.state.scene.building_sets == sets);
    }
    std::printf("    30 folders: %zu files left out as misfits, %zu pieces made\n", misfits_seen, made_seen);
    GIANT_CHECK(misfits_seen > usize{100} && made_seen > usize{20});
}

GIANT_TEST("building openings: windows from each side's middle out, solid ends, the door on the longest side's middle") {
    world::BuildingSet set;
    set.name = "s";
    for (const BuildingRole r : {BuildingRole::wall, BuildingRole::window, BuildingRole::door, BuildingRole::corner}) {
        set.pieces.push_back({r, "", "s: k", 1.0f});
    }
    // 28 x 8: long sides of 7 walls, short of 2.
    const std::vector<DVec3> points = {{0, 0, 0}, {28, 0, 0}, {28, 0, 8}, {0, 0, 8}};
    std::vector<PiecePlace> storey = plan_walls(set, points, true, true);
    add_openings(set, storey, 2, true);
    std::string sides[4];
    for (const PiecePlace& p : storey) {
        if (p.side == PiecePlace::k_no_side) continue;
        std::string& line = sides[p.side];
        if (line.size() <= p.along) line.resize(p.along + 1, '?');
        line[p.along] = p.role == BuildingRole::window ? 'W' : p.role == BuildingRole::door ? 'D' : '-';
    }
    GIANT_CHECK(sides[0] == "-W-D-W-"); // (from the middle out, every second; the ends solid)
    GIANT_CHECK(sides[1] == "WW"); // (an even side's two middle walls alike: symmetric)
    GIANT_CHECK(sides[2] == "-W-W-W-");
    GIANT_CHECK(sides[3] == "WW");
    // Every third, no door; nothing for a set without windows or doors; cut walls stay walls.
    storey = plan_walls(set, points, true, true);
    add_openings(set, storey, 3, false);
    usize windows = 0;
    for (const PiecePlace& p : storey) windows += p.role == BuildingRole::window;
    GIANT_CHECK(windows == usize{6}); // a long side's middle only (its ends solid), both of a short side's
    world::BuildingSet plain = set;
    plain.pieces.resize(1);
    storey = plan_walls(plain, points, true, true);
    add_openings(plain, storey, 1, true);
    for (const PiecePlace& p : storey) GIANT_CHECK(p.role == BuildingRole::wall || p.role == BuildingRole::corner);
    const std::vector<DVec3> odd = {{0, 0, 0}, {10.5, 0, 0}, {10.5, 0, 4}, {0, 0, 4}};
    storey = plan_walls(set, odd, true, true);
    add_openings(set, storey, 1, false);
    for (const PiecePlace& p : storey) {
        if (p.stretch != 1.0f) GIANT_CHECK(p.role == BuildingRole::wall);
    }
}

GIANT_TEST("building swaps: a piece swapped in place for another role or variant keeps its place and cut, undo puts it back") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", "grey box"}}).ok);
    // A line 11 m long: two whole walls and one cut to 3 m.
    const ai::CommandResult r = f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(11, 0, 0)}}, {"corners", false}});
    GIANT_CHECK(r.ok);
    std::vector<world::EntityId> ids;
    for (const Json& id : r.value["ids"]) ids.push_back(id.get<world::EntityId>());
    GIANT_CHECK(ids.size() == usize{3});
    const world::Entity before = *f.state.scene.find(ids[0]);
    const std::string cut_was = f.state.scene.find(ids[2])->kit;
    GIANT_CHECK(cut_was.find(" cut ") != std::string::npos);
    // A wall and the cut wall to windows: same places, the cut one cut the same.
    ai::CommandResult s = f.run("swap_building_pieces", {{"ids", {ids[0], ids[2]}}, {"role", "window"}});
    GIANT_CHECK(s.ok);
    const world::Entity& swapped = *f.state.scene.find(ids[0]);
    GIANT_CHECK(swapped.kit == "grey box: window");
    GIANT_CHECK(swapped.name == "window");
    GIANT_CHECK(swapped.transform == before.transform);
    const std::string cut_now = f.state.scene.find(ids[2])->kit;
    GIANT_CHECK(cut_now.starts_with("grey box: window cut "));
    GIANT_CHECK(cut_now.substr(cut_now.find(" cut ")) == cut_was.substr(cut_was.find(" cut ")));
    GIANT_CHECK(s.value["kits_made"].size() == usize{1});
    // Back to a wall: the kits already there (nothing made).
    s = f.run("swap_building_pieces", {{"ids", {ids[2]}}, {"role", "wall"}});
    GIANT_CHECK(s.ok && s.value["kits_made"].empty());
    GIANT_CHECK(f.state.scene.find(ids[2])->kit == cut_was);
    // Undo twice: as built, the made cut window gone.
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.find(ids[0])->kit == before.kit);
    GIANT_CHECK(f.state.scene.find(ids[0])->name == "wall");
    GIANT_CHECK(f.state.scene.find(ids[2])->kit == cut_was);
    GIANT_CHECK(f.state.scene.find_kit(cut_now) == nullptr);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.state.scene.find(ids[2])->kit == cut_now);
    GIANT_CHECK(f.state.scene.find_kit(cut_now) != nullptr);
    // Already that piece (one wall variant): nothing swapped, no undo step.
    const usize steps = f.commands.undo_history().size();
    s = f.run("swap_building_pieces", {{"ids", {ids[1]}}});
    GIANT_CHECK(s.ok && s.value["swapped"] == 0);
    GIANT_CHECK(f.commands.undo_history().size() == steps);
    // A set of the scene's own kits (any names): its pieces swap too.
    world::Kit crate = *f.state.scene.find_kit("grey box: wall");
    crate.name = "Stone wall";
    f.state.scene.kits.push_back(crate);
    crate.name = "Stone window";
    f.state.scene.kits.push_back(crate);
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "stone"}, {"files", {f.file("Wall.glb")}}}).ok);
    GIANT_CHECK(f.run("set_building_set", {{"name", "stone"}, {"pieces", {{{"role", "wall"}, {"kit", "Stone wall"}}, {{"role", "window"}, {"kit", "Stone window"}}}}}).ok);
    const ai::CommandResult stone =
        f.run("place_building_pieces", {{"set", "stone"}, {"pieces", {{{"role", "wall"}, {"at", at(0, 0, 20)}}}}});
    GIANT_CHECK(stone.ok);
    GIANT_CHECK(f.run("swap_building_pieces", {{"ids", stone.value["ids"]}, {"role", "window"}}).ok);
    GIANT_CHECK(f.state.scene.find(stone.value["ids"][0].get<world::EntityId>())->kit == "Stone window");
    // Refused: a thing not from a set, a role the set lacks, a variant past its pieces, a missing id.
    const ai::CommandResult cube = f.run("create_entity", {{"shape", "cube"}});
    GIANT_CHECK(cube.ok);
    GIANT_CHECK(!f.run("swap_building_pieces", {{"ids", {cube.value["id"]}}}).ok);
    GIANT_CHECK(!f.run("swap_building_pieces", {{"ids", {ids[1]}}, {"role", "roof_ridge"}}).ok);
    GIANT_CHECK(!f.run("swap_building_pieces", {{"ids", {ids[1]}}, {"variant", 5}}).ok);
    GIANT_CHECK(!f.run("swap_building_pieces", {{"ids", {999999}}}).ok);
}

GIANT_TEST("building swaps: mesh pieces step to the next variant, and a wall of one file becomes its window kit") {
    Fixture f;
    write_box(f.folder / "Wall_A.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Wall_B.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Wall_C.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Window.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "t"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const ai::CommandResult r =
        f.run("place_building_pieces", {{"set", "t"}, {"pieces", {{{"role", "wall"}, {"at", at(0, 0, 0)}, {"variant", 0}}}}});
    GIANT_CHECK(r.ok);
    const world::EntityId id = r.value["ids"][0].get<world::EntityId>();
    std::vector<std::string> seen = {f.state.scene.find(id)->kit};
    for (int i = 0; i < 3; ++i) {
        GIANT_CHECK(f.run("swap_building_pieces", {{"ids", {id}}}).ok);
        seen.push_back(f.state.scene.find(id)->kit);
    }
    GIANT_CHECK(seen[0] == "t: wall Wall_A");
    GIANT_CHECK(seen[1] == "t: wall Wall_B");
    GIANT_CHECK(seen[2] == "t: wall Wall_C");
    GIANT_CHECK(seen[3] == seen[0]); // round again
    GIANT_CHECK(f.run("swap_building_pieces", {{"ids", {id}}, {"role", "window"}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->kit == "t: window Window");
    GIANT_CHECK(f.state.scene.find_kit("t: window Window")->pieces[0].hull.empty());
    // One cut to fit stays cut: to the next variant, and to another role (it stood whole in the gap before).
    const ai::CommandResult walls = f.run("build_walls", {{"set", "t"}, {"points", {at(0, 0, 20), at(5.2, 0, 20)}}});
    GIANT_CHECK(walls.ok && walls.value["ids"].size() == usize{2});
    if (!walls.ok || walls.value["ids"].size() != usize{2}) return;
    const world::EntityId short_one = walls.value["ids"][1].get<world::EntityId>();
    GIANT_CHECK(f.state.scene.find(short_one)->kit.ends_with(" cut 0.3000"));
    for (const char* role : {"wall", "wall", "window"}) {
        const std::string was = f.state.scene.find(short_one)->kit;
        GIANT_CHECK(f.run("swap_building_pieces", {{"ids", {short_one}}, {"role", role}}).ok);
        const std::string now = f.state.scene.find(short_one)->kit;
        GIANT_CHECK(now != was && now.ends_with(" cut 0.3000"));
        const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, *f.state.scene.find(short_one));
        // (Spelled with three decimals, as scenes saved in the first days have it: the same.)
        world::Kit old = *f.state.scene.find_kit(now);
        old.name.pop_back();
        world::Entity as_old = *f.state.scene.find(short_one);
        as_old.kit = old.name;
        f.state.scene.kits.push_back(old);
        const std::optional<PlacedPiece> of_old = building_piece_of(f.state.scene, as_old);
        GIANT_CHECK(of_old.has_value() && std::abs(of_old->by.x - 0.3f) < 1e-6f);
        f.state.scene.kits.pop_back();
        GIANT_CHECK(piece.has_value() && std::abs(piece->by.x - 0.3f) < 1e-6f && world::to_string(piece->role) == std::string_view(role));
    }
}

GIANT_TEST("building swaps stress: 20,000 pieces swapped in one step stay quick and undo whole") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set", {{"name", "grey box"}}).ok);
    Json pieces = Json::array();
    for (int i = 0; i < 20000; ++i) pieces.push_back({{"role", "wall"}, {"at", at(4.0 * (i % 100), 3.0 * (i / 100), 0)}});
    const ai::CommandResult r = f.run("place_building_pieces", {{"set", "grey box"}, {"pieces", pieces}});
    GIANT_CHECK(r.ok);
    const auto start = std::chrono::steady_clock::now();
    const ai::CommandResult s = f.run("swap_building_pieces", {{"ids", r.value["ids"]}, {"role", "window"}});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    GIANT_CHECK(s.ok);
    std::printf("    20,000 pieces swapped in %.0f ms\n", ms);
    GIANT_CHECK(ms < 5000.0);
    usize windows = 0;
    for (const world::Entity& e : f.state.scene.entities()) windows += e.kit == "grey box: window";
    GIANT_CHECK(windows == usize{20000});
    GIANT_CHECK(f.commands.undo());
    for (const world::Entity& e : f.state.scene.entities()) GIANT_CHECK(e.kit == "grey box: wall");
    // 20,000 cut walls (100 sizes) to windows and back: each size's cut kit made or checked once.
    std::vector<std::string> cut_kits;
    for (int i = 0; i < 100; ++i) {
        const ai::CommandResult line =
            f.run("build_walls", {{"set", "grey box"}, {"points", {at(0, 0, 60 + i), at(4.3 + 0.01 * i, 0, 60 + i)}}, {"corners", false}});
        GIANT_CHECK(line.ok);
        cut_kits.push_back(f.state.scene.find(line.value["ids"].back().get<world::EntityId>())->kit);
    }
    Json cut_ids = Json::array();
    for (int i = 0; i < 20000; ++i) {
        world::Entity e;
        e.name = "wall";
        e.shape = world::Shape::kit;
        e.kit = cut_kits[static_cast<usize>(i % 100)];
        e.transform.position = {4.0 * (i % 100), 3.0 * (i / 100), 200.0};
        cut_ids.push_back(f.state.scene.add(std::move(e)));
    }
    const auto start_cut = std::chrono::steady_clock::now();
    const ai::CommandResult w = f.run("swap_building_pieces", {{"ids", cut_ids}, {"role", "window"}});
    GIANT_CHECK(w.ok && w.value["kits_made"].size() == usize{100});
    GIANT_CHECK(f.run("swap_building_pieces", {{"ids", cut_ids}, {"role", "wall"}}).ok);
    const double cut_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_cut).count();
    std::printf("    20,000 cut pieces swapped there and back in %.0f ms\n", cut_ms);
    GIANT_CHECK(cut_ms < 8000.0);
    for (const Json& id : cut_ids) {
        GIANT_CHECK(f.state.scene.find(id.get<world::EntityId>())->kit.starts_with("grey box: wall cut "));
    }
}

GIANT_TEST("building stairs and height: a flight up each storey but the top, far from the door, the tile over it open") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const Json rect = {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)};
    // 10 m high at 3 m a storey: 3 storeys.
    const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"height", 10.0}, {"roof", "none"}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["storeys"] == 3);
    std::vector<const world::Entity*> flights;
    std::array<usize, 3> floors{};
    std::vector<DVec3> tiles[3];
    DVec3 door{};
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        const auto storey = static_cast<usize>(std::lround(e.transform.position.y / 3.0));
        if (e.name == "stairs") flights.push_back(&e);
        if (e.name == "floor") {
            ++floors[storey];
            tiles[storey].push_back(e.transform.position);
        }
        if (e.name == "door") door = e.transform.position;
    }
    GIANT_CHECK(flights.size() == usize{2});
    GIANT_CHECK(floors[0] == usize{6} && floors[1] == usize{5} && floors[2] == usize{5});
    // A well on one tile: open on every storey over the ground, each storey's stairs filling it, one over the other.
    if (flights.size() != usize{2}) return;
    KitBoxes boxes;
    const std::optional<WorldBox> b0 = entity_box(f.state.scene, &f.meshes, *flights[0], &boxes);
    const std::optional<WorldBox> b1 = entity_box(f.state.scene, &f.meshes, *flights[1], &boxes);
    GIANT_CHECK(b0 && b1);
    if (!b0 || !b1) return;
    const double wx = std::min(b0->lo.x, b1->lo.x), wz = std::min(b0->lo.z, b1->lo.z);
    GIANT_CHECK_NEAR(std::max(b0->hi.x, b1->hi.x) - wx, 4.0, 1e-3);
    GIANT_CHECK_NEAR(std::max(b0->hi.z, b1->hi.z) - wz, 4.0, 1e-3);
    for (const WorldBox* b : {&*b0, &*b1}) {
        GIANT_CHECK_NEAR(b->hi.x - b->lo.x, 4.0, 1e-3);
        GIANT_CHECK_NEAR(b->hi.z - b->lo.z, 4.0, 1e-3);
        GIANT_CHECK_NEAR(b->hi.y - b->lo.y, 3.0, 1e-3);
    }
    GIANT_CHECK(flights[0]->transform.rotation == flights[1]->transform.rotation);
    GIANT_CHECK_NEAR(std::abs(b0->lo.y - b1->lo.y), 3.0, 1e-3);
    // The stairs themselves: two flights of 8 treads and a half landing across the far end, a tread no
    // steeper than 0.19 m up for 0.375 m along; under the flight over it at least 2.6 m clear.
    {
        const world::Kit* stairs = f.state.scene.find_kit("grey box: stairs");
        GIANT_CHECK(stairs != nullptr && stairs->pieces.size() == usize{17});
        if (stairs != nullptr && stairs->pieces.size() == usize{17}) {
            GIANT_CHECK(stairs_have_landings(f.state.scene, f.state.scene.building_sets.front()));
            const auto top = [&](usize i) { return stairs->pieces[i].transform.position.y + static_cast<double>(stairs->pieces[i].transform.scale.y) * 0.5; };
            const auto bottom = [&](usize i) { return stairs->pieces[i].transform.position.y - static_cast<double>(stairs->pieces[i].transform.scale.y) * 0.5; };
            for (usize i = 0; i < 17; ++i) {
                const world::KitPiece& p = stairs->pieces[i];
                if (i > 0) GIANT_CHECK(top(i) - top(i - 1) < 0.19 && top(i) - top(i - 1) > -1e-6);
                if (i == 8) {
                    GIANT_CHECK(p.name == "landing");
                    GIANT_CHECK_NEAR(top(i), 1.5, 1e-6);
                    GIANT_CHECK_NEAR(static_cast<double>(p.transform.scale.z), 4.0, 1e-6);
                    GIANT_CHECK(p.transform.scale.x >= 0.9f);
                    continue;
                }
                GIANT_CHECK(p.transform.scale.x > 0.3f); // a tread to stand on
                GIANT_CHECK((p.transform.position.z < 2.0) == (i < 8)); // up on one half, back on the other
                // (The same tread a storey up is over it: clear between them.)
                GIANT_CHECK(bottom(i) + 3.0 - top(i) > 2.6);
            }
            GIANT_CHECK_NEAR(top(16), 3.0, 1e-6);
            // (The last tread is at the side the first is: x near 0.)
            GIANT_CHECK(stairs->pieces[0].transform.position.x < 0.4 && stairs->pieces[16].transform.position.x < 0.4);
        }
    }
    const auto tile_at = [&](usize k, double x, double z) {
        return std::any_of(tiles[k].begin(), tiles[k].end(), [&](const DVec3& t) { return std::abs(t.x - x) < 1e-6 && std::abs(t.z - z) < 1e-6; });
    };
    GIANT_CHECK(tile_at(0, wx, wz));
    GIANT_CHECK(!tile_at(1, wx, wz) && !tile_at(2, wx, wz));
    // Not the door's tile row: farther from it than the house's middle.
    GIANT_CHECK(std::hypot(wx + 2.0 - door.x, wz + 2.0 - door.z) > 4.0);
    // Placed, each storey's is clear under the one over it: over every tread and the landing at least 2.6 m
    // to the lowest thing of the next storey's stairs above that spot.
    {
        const world::Kit* stairs = f.state.scene.find_kit("grey box: stairs");
        const world::Entity& lower = flights[0]->transform.position.y < flights[1]->transform.position.y ? *flights[0] : *flights[1];
        const world::Entity& upper = &lower == flights[0] ? *flights[1] : *flights[0];
        const auto box_of = [&](const world::Entity& e, const world::KitPiece& p) {
            const Vec3 half = p.transform.scale * 0.5f;
            const Vec3 at{static_cast<float>(p.transform.position.x), static_cast<float>(p.transform.position.y), static_cast<float>(p.transform.position.z)};
            return world_box(e.transform.position, e.transform.rotation, Vec3{1.0f, 1.0f, 1.0f}, at - half, at + half);
        };
        if (stairs != nullptr) {
            for (const world::KitPiece& under : stairs->pieces) {
                const WorldBox a = box_of(lower, under);
                for (const world::KitPiece& over : stairs->pieces) {
                    const WorldBox b = box_of(upper, over);
                    const bool above = std::min(a.hi.x, b.hi.x) - std::max(a.lo.x, b.lo.x) > 0.01 && std::min(a.hi.z, b.hi.z) - std::max(a.lo.z, b.lo.z) > 0.01;
                    if (above) GIANT_CHECK(b.lo.y - a.hi.y > 2.6);
                }
            }
        }
    }
    // A grey box made before landings were (one straight flight): its flights switch back as they did, each
    // storey's turned half round from the last; made anew with buildings standing, its stairs stay straight
    // (said), so those buildings' stairs still fit; asked for, or with none standing, they get the landing.
    {
        Fixture old;
        GIANT_CHECK(old.run("make_grey_box_set", {{"stairs", "straight"}}).ok);
        GIANT_CHECK(!stairs_have_landings(old.state.scene, old.state.scene.building_sets.front()));
        GIANT_CHECK(old.state.scene.find_kit("grey box: stairs")->pieces.size() == usize{17}); // (3 m in 17 steps)
        const ai::CommandResult again_empty = old.run("make_grey_box_set", {{"replace", true}});
        GIANT_CHECK(again_empty.ok && again_empty.value["stairs"] == "landing"); // (nothing stands with them)
        GIANT_CHECK(old.run("make_grey_box_set", {{"stairs", "straight"}, {"replace", true}}).ok);
        const ai::CommandResult was = old.run("build_building", {{"set", "grey box"}, {"points", rect}, {"storeys", 3}, {"roof", "none"}});
        GIANT_CHECK(was.ok);
        std::vector<Quat> turns;
        if (was.ok) {
            for (const Json& id : was.value["ids"]) {
                const world::Entity& e = *old.state.scene.find(id.get<world::EntityId>());
                if (e.name == "stairs") turns.push_back(e.transform.rotation);
            }
        }
        GIANT_CHECK(turns.size() == usize{2} && !(turns[0] == turns[1]));
        const ai::CommandResult anew = old.run("make_grey_box_set", {{"replace", true}});
        GIANT_CHECK(anew.ok && anew.value["stairs"] == "straight");
        GIANT_CHECK(!stairs_have_landings(old.state.scene, old.state.scene.building_sets.front()));
        const ai::CommandResult asked = old.run("make_grey_box_set", {{"replace", true}, {"stairs", "landing"}});
        GIANT_CHECK(asked.ok && asked.value["stairs"] == "landing");
        GIANT_CHECK(stairs_have_landings(old.state.scene, old.state.scene.building_sets.front()));
    }
    // One tile of floor: nothing beside the well to step from, so no stairs, and said. Two tiles: stairs.
    {
        const ai::CommandResult one = f.run("build_building", {{"set", "grey box"}, {"points", {at(200, 0, 0), at(204, 0, 0), at(204, 0, 4), at(200, 0, 4)}}, {"storeys", 2}, {"roof", "none"}});
        GIANT_CHECK(one.ok && one.value.contains("no_stairs"));
        usize one_flights = 0, two_flights = 0;
        if (one.ok) for (const Json& id : one.value["ids"]) one_flights += f.state.scene.find(id.get<world::EntityId>())->name == "stairs" ? usize{1} : usize{0};
        const ai::CommandResult two = f.run("build_building", {{"set", "grey box"}, {"points", {at(300, 0, 0), at(308, 0, 0), at(308, 0, 4), at(300, 0, 4)}}, {"storeys", 2}, {"roof", "none"}});
        GIANT_CHECK(two.ok && !two.value.contains("no_stairs"));
        if (two.ok) for (const Json& id : two.value["ids"]) two_flights += f.state.scene.find(id.get<world::EntityId>())->name == "stairs" ? usize{1} : usize{0};
        GIANT_CHECK(one_flights == usize{0} && two_flights == usize{1});
    }
    // Other modules: treads to stand on and a landing no thicker than a tread's slab, however thick the walls.
    for (const auto& [w, h, t] : {std::tuple{2.0, 2.5, 0.2}, std::tuple{0.5, 0.5, 0.05}, std::tuple{8.0, 6.0, 3.0}, std::tuple{100.0, 20.0, 10.0}}) {
        for (const auto& [role, kit] : grey_box_kits("g", w, h, t)) {
            if (role != BuildingRole::stairs) continue;
            double top = 0.0;
            for (const world::KitPiece& p : kit.pieces) {
                GIANT_CHECK(p.transform.scale.x > 0.0f && p.transform.scale.y > 0.0f && p.transform.scale.z > 0.0f);
                const double lo = p.transform.position.y - static_cast<double>(p.transform.scale.y) * 0.5;
                const double hi = p.transform.position.y + static_cast<double>(p.transform.scale.y) * 0.5;
                GIANT_CHECK(lo > -1e-6 && hi - lo < std::max(h * 0.5, 0.3) + 1e-6 && hi - top < 0.23 && hi >= top - 1e-6);
                if (p.name == "landing") GIANT_CHECK(hi - lo < 0.4);
                top = hi;
            }
            GIANT_CHECK_NEAR(top, h, 1e-5);
        }
    }
    // A set with the landing stairs and a flight of another kind beside them: no stairs, and said.
    {
        Fixture mixed;
        GIANT_CHECK(mixed.run("make_grey_box_set").ok);
        Json pieces = Json::array();
        for (const world::BuildingPiece& p : mixed.state.scene.building_sets.front().pieces) pieces.push_back({{"role", world::to_string(p.role)}, {"kit", p.kit}});
        pieces.push_back({{"role", "stairs"}, {"mesh", "@box/4000x3000x2000"}});
        GIANT_CHECK(mixed.run("set_building_set", {{"name", "grey box"}, {"pieces", pieces}}).ok);
        const ai::CommandResult r2 = mixed.run("build_building", {{"set", "grey box"}, {"points", rect}, {"storeys", 3}, {"roof", "none"}});
        GIANT_CHECK(r2.ok && r2.value.contains("no_stairs"));
    }
    // Off: no flights, every floor whole. One storey: none. Both storeys and height: refused.
    const ai::CommandResult plain =
        f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"storeys", 3}, {"stairs", false}, {"roof", "none"}});
    GIANT_CHECK(plain.ok);
    usize plain_floors = 0, plain_flights = 0;
    for (const Json& id : plain.value["ids"]) {
        const std::string& name = f.state.scene.find(id.get<world::EntityId>())->name;
        plain_floors += name == "floor";
        plain_flights += name == "stairs";
    }
    GIANT_CHECK(plain_floors == usize{18} && plain_flights == usize{0});
    GIANT_CHECK(!f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"storeys", 2}, {"height", 6.0}}).ok);
    const ai::CommandResult low = f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"height", 1.0}});
    GIANT_CHECK(low.ok && low.value["storeys"] == 1);
}

GIANT_TEST("building stairs stand: simulated, a house's stairs and landings hold on every storey, and fall where a blast takes them") {
    BreakFixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)}}, {"storeys", 4}, {"roof", "flat"}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    std::vector<world::EntityId> stairs;
    for (const Json& id : r.value["ids"]) {
        if (f.state.scene.find(id.get<world::EntityId>())->name == "stairs") stairs.push_back(id.get<world::EntityId>());
    }
    GIANT_CHECK(stairs.size() == usize{3});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frames(240);
    usize fell = 0;
    for (const Json& id : r.value["ids"]) fell += f.down(id.get<world::EntityId>());
    GIANT_CHECK(fell == usize{0}); // (nothing gives by itself: treads hold to each other, the landing and the floors)
    if (stairs.size() != 3) return;
    const DVec3 at_stairs = f.state.scene.find(stairs[0])->transform.position;
    GIANT_CHECK(f.run("explode", {{"position", {at_stairs.x, 1.0, at_stairs.z}}, {"kilograms", 10}}).ok);
    f.frames(300);
    usize loose = 0;
    for (const world::EntityId id : stairs) loose += f.down(id);
    std::printf("  stairs pieces loose after a 10 kg charge at their foot: %zu of 51\n", loose);
    GIANT_CHECK(loose >= 4);
}

GIANT_TEST("building roofs stand: simulated, a hip roof holds on its walls, and a blast under it brings pieces of it down") {
    BreakFixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)}}, {"roof", "hip"}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frames(240);
    usize fell = 0;
    for (const Json& id : r.value["ids"]) fell += f.down(id.get<world::EntityId>());
    GIANT_CHECK(fell == usize{0});
    GIANT_CHECK(f.run("explode", {{"position", {6.0, 2.5, 4.0}}, {"kilograms", 20}}).ok);
    f.frames(300);
    usize hips = 0;
    for (const Json& id : r.value["ids"]) {
        if (f.state.scene.find(id.get<world::EntityId>())->name == "roof_hip") hips += f.down(id.get<world::EntityId>());
    }
    std::printf("  hip triangle strips loose after a 20 kg charge under the roof: %zu\n", hips);
    GIANT_CHECK(hips >= 4);
    for (const auto& [id, list] : f.physics.piece_poses()) {
        for (const sim::PiecePose& pose : list) GIANT_CHECK(std::isfinite(pose.at.position.y) && pose.at.position.y > -2.0);
    }
}

GIANT_TEST("building roof edges: a set's gutter runs along every eave, level with the tiles, unbroken, its outer side out") {
    // How the file is made: along x with its back at its origin and its body to +z, the same to -z, along z, round
    // its origin, and a shorter one than the module.
    struct Make {
        const char* what;
        Vec3 lo, hi;
        bool lip_at_low; // which end of its depth is outside
        double run;
    };
    const Make makes[] = {{"back at its origin, +z", {0, -0.15f, 0}, {4, 0, 0.12f}, false, 4.0},
                          {"back at its origin, -z", {0, -0.15f, -0.12f}, {4, 0, 0}, true, 4.0},
                          {"round its origin", {-2, 0, -0.06f}, {2, 0.15f, 0.06f}, false, 4.0},
                          {"three metres long", {0, 0, 0}, {3, 0.15f, 0.12f}, false, 3.0},
                          {"along z", {0, 0, 0}, {0.12f, 0.15f, 4}, false, 4.0}};
    struct House {
        double a, b, pitch, past;
        const char* roof;
        int wind;
        double turned;
    };
    const House houses[] = {{12, 8, 35, 0.4, "gable", 0, 0.0}, {12, 8, 35, 0.4, "hip", 0, 0.0},   {13.3, 7.1, 25, 0.4, "gable", 1, 33.0}, {13.3, 7.1, 25, 0.4, "hip", 1, 33.0},
                            {8, 8, 45, 1.0, "hip", 0, 0.0},    {12, 8, 60, 0.4, "gable", 0, -71.0}, {12, 8, 35, 0.0, "gable", 0, 0.0},     {12, 8, 35, 0.0, "hip", 1, 0.0},
                            {4, 4, 35, 0.4, "gable", 0, 0.0},  {8, 21, 5, 2.0, "hip", 0, 12.0}};
    for (const Make& make : makes) {
        Fixture f;
        write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
        write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
        write_box(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
        write_box(f.folder / "Gutter.glb", make.lo, make.hi);
        const ai::CommandResult set = f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}});
        GIANT_CHECK(set.ok);
        const std::vector<RoofEdgePiece> pieces = roof_edge_pieces(f.state, f.state.scene.building_sets[0], true);
        GIANT_CHECK(pieces.size() == usize{1});
        if (pieces.empty()) continue;
        GIANT_CHECK_NEAR(pieces[0].hi.x - pieces[0].lo.x, make.run, 1e-4);
        GIANT_CHECK(pieces[0].turned == make.lip_at_low);
        usize laid = 0;
        for (usize n = 0; n < std::size(houses); ++n) {
            const House& h = houses[n];
            const double x0 = 100.0 * static_cast<double>(n), turn = h.turned * 3.14159265358979323846 / 180.0;
            const auto world_point = [&](double x, double z) { return at(x0 + x * std::cos(turn) - z * std::sin(turn), 0, x * std::sin(turn) + z * std::cos(turn)); };
            const auto local = [&](const DVec3& p) {
                const double x = p.x - x0;
                return DVec3{x * std::cos(turn) + p.z * std::sin(turn), p.y, -x * std::sin(turn) + p.z * std::cos(turn)};
            };
            Json rect = {world_point(0, 0), world_point(h.a, 0), world_point(h.a, h.b), world_point(0, h.b)};
            if (h.wind == 1) rect = {rect[0], rect[3], rect[2], rect[1]};
            const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", rect}, {"roof", h.roof}, {"pitch", h.pitch}, {"overhang", h.past}});
            GIANT_CHECK(r.ok && !r.value.contains("no_roof_edges"));
            if (!r.ok) continue;
            // The slabs' lowest top corner (the eave) and how far out it lies.
            double eave_y = 1e9;
            DVec3 roof_lo{1e9, 1e9, 1e9}, roof_hi{-1e9, -1e9, -1e9}; // the slabs' top faces, in the house's frame
            for (const Json& id : r.value["ids"]) {
                const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
                if (e.name != "roof") continue;
                const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
                GIANT_CHECK(piece.has_value());
                if (!piece) continue;
                const Vec3 low = rotate(e.transform.rotation, Vec3{0.0f, 0.0f, 4.0f * piece->by.z});
                eave_y = std::min(eave_y, e.transform.position.y + static_cast<double>(low.y));
                for (int c = 0; c < 4; ++c) {
                    const Vec3 t = rotate(e.transform.rotation, Vec3{c & 1 ? 4.0f * piece->by.x : 0.0f, 0.0f, c & 2 ? 4.0f * piece->by.z : 0.0f});
                    const DVec3 p = local(e.transform.position + DVec3{t.x, t.y, t.z});
                    roof_lo = {std::min(roof_lo.x, p.x), std::min(roof_lo.y, p.y), std::min(roof_lo.z, p.z)};
                    roof_hi = {std::max(roof_hi.x, p.x), std::max(roof_hi.y, p.y), std::max(roof_hi.z, p.z)};
                }
            }
            // Each edge piece's box in the house's own frame, by the side it hangs on.
            struct Run {
                double from = 1e9, to = -1e9, sum = 0.0, back = 0.0, front = 0.0;
            };
            std::map<std::string, Run> sides;
            for (const Json& id : r.value["ids"]) {
                const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
                if (e.name != "roof_edge") continue;
                ++laid;
                const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
                GIANT_CHECK(piece.has_value());
                if (!piece) continue;
                // Its kit's box (unturned), cut along x, taken to the world by its place.
                DVec3 lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
                DVec3 outer{};
                for (int c = 0; c < 8; ++c) {
                    const RoofEdgePiece& q = pieces[0];
                    const Vec3 k{static_cast<float>((c & 1 ? q.hi.x : q.lo.x) * static_cast<double>(piece->by.x)), static_cast<float>(c & 2 ? q.hi.y : q.lo.y), static_cast<float>(c & 4 ? q.hi.z : q.lo.z)};
                    const Vec3 t = rotate(e.transform.rotation, k);
                    const DVec3 p = local(e.transform.position + DVec3{t.x, t.y, t.z});
                    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
                    if (((c & 4) != 0) != q.turned) outer += p * 0.25; // (the middle of its outer face)
                }
                GIANT_CHECK_NEAR(hi.y, eave_y, 2e-3); // level with the tiles' low edge
                const bool along_x = hi.x - lo.x > hi.z - lo.z;
                const DVec3 mid = (lo + hi) * 0.5;
                const std::string side = along_x ? (mid.z < h.b * 0.5 ? "-z" : "+z") : (mid.x < h.a * 0.5 ? "-x" : "+x");
                Run& run = sides[side];
                run.from = std::min(run.from, along_x ? lo.x : lo.z);
                run.to = std::max(run.to, along_x ? hi.x : hi.z);
                run.sum += along_x ? hi.x - lo.x : hi.z - lo.z;
                // How far out of the outline its back and its outer face are.
                const auto out = [&](const DVec3& p) { return side == "-z" ? -p.z : side == "+z" ? p.z - h.b : side == "-x" ? -p.x : p.x - h.a; };
                run.back = std::min(out(lo), out(hi));
                run.front = out(outer);
                GIANT_CHECK_NEAR(run.front - run.back, 0.12, 2e-3); // its outer side away from the house
                GIANT_CHECK(run.back > 0.1 - 0.011);                // clear of the walls' faces (a centimetre in)
            }
            const bool hip = std::string_view(h.roof) == "hip";
            GIANT_CHECK(sides.size() == (hip ? usize{4} : usize{2}));
            if (sides.size() != (hip ? usize{4} : usize{2})) continue;
            for (const auto& [name, run] : sides) GIANT_CHECK_NEAR(run.sum, run.to - run.from, 3e-3); // end to end: no gap, no overlap
            for (const auto& [name, run] : sides) {
                // On the slabs' low edge, a centimetre in (or on the walls' faces, where the roof ends over them).
                const double low = name == "-z" ? -roof_lo.z : name == "+z" ? roof_hi.z - h.b : name == "-x" ? -roof_lo.x : roof_hi.x - h.a;
                GIANT_CHECK_NEAR(run.back, std::max(low, 0.1) - 0.01, 3e-3);
                if (hip) continue;
                const bool on_x = name[1] == 'z'; // (it runs along x: from end to end of the slabs)
                GIANT_CHECK_NEAR(run.from, on_x ? roof_lo.x : roof_lo.z, 3e-3);
                GIANT_CHECK_NEAR(run.to, on_x ? roof_hi.x : roof_hi.z, 3e-3);
            }
            if (hip) {
                // The corners closed: one pair of sides runs to the other's outer faces, the other between their backs.
                const Run &xl = sides["-x"], &xh = sides["+x"], &zl = sides["-z"], &zh = sides["+z"];
                const bool z_long = zl.to - zl.from > h.a + 2.0 * xl.back + 0.1;
                const Run &l0 = z_long ? zl : xl, &l1 = z_long ? zh : xh, &s0 = z_long ? xl : zl, &s1 = z_long ? xh : zh;
                const double la = z_long ? h.a : h.b, lb = z_long ? h.b : h.a;
                for (const Run* l : {&l0, &l1}) {
                    GIANT_CHECK_NEAR(l->from, -s0.front, 3e-3);
                    GIANT_CHECK_NEAR(l->to, la + s1.front, 3e-3);
                }
                for (const Run* q : {&s0, &s1}) {
                    GIANT_CHECK_NEAR(q->from, -l0.back, 3e-3);
                    GIANT_CHECK_NEAR(q->to, lb + l1.back, 3e-3);
                }
            }
        }
        std::printf("    %s: %zu pieces on %zu houses, %zu kits\n", make.what, laid, std::size(houses), f.state.scene.kits.size());
        // Off: none. No roof: none; a flat one all round. And undo takes them with the house.
        const auto edges_in = [&](const ai::CommandResult& r) {
            usize count = 0;
            for (const Json& id : r.value["ids"]) count += f.state.scene.find(id.get<world::EntityId>())->name == "roof_edge" ? usize{1} : usize{0};
            return count;
        };
        const Json plain = {at(0, 0, 200), at(12, 0, 200), at(12, 0, 208), at(0, 0, 208)};
        const ai::CommandResult off = f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof_edges", false}});
        GIANT_CHECK(off.ok && edges_in(off) == usize{0});
        const ai::CommandResult flat = f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "flat"}});
        GIANT_CHECK(flat.ok && edges_in(flat) > usize{0});
        const ai::CommandResult open = f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "none"}});
        GIANT_CHECK(open.ok && edges_in(open) == usize{0});
        const usize before = f.state.scene.entities().size();
        const ai::CommandResult on = f.run("build_building", {{"set", "art"}, {"points", plain}});
        GIANT_CHECK(on.ok && edges_in(on) > usize{0});
        GIANT_CHECK(f.commands.undo() && f.state.scene.entities().size() == before);
    }
}

GIANT_TEST("building roof edges: only strips run along an eave, corners and panels are left out and said, a kit given by hand does") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof_Corner.glb", {0, 0, 0}, {4, 0.2f, 4});
    write_box(f.folder / "Roof_End.glb", {0, 0, 0}, {0.3f, 0.3f, 0.3f});
    write_box(f.folder / "Roof_Side.glb", {0, 0, 0}, {4, 1.5f, 0.2f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const Json plain = {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)};
    const auto edges_in = [&](const ai::CommandResult& r) {
        std::set<std::string> kits;
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name == "roof_edge") kits.insert(e.kit);
        }
        return kits;
    };
    const ai::CommandResult none = f.run("build_building", {{"set", "art"}, {"points", plain}});
    GIANT_CHECK(none.ok && none.value.contains("no_roof_edges") && edges_in(none).empty());
    GIANT_CHECK(!f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof_edges", false}}).value.contains("no_roof_edges"));
    GIANT_CHECK(!f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "none"}}).value.contains("no_roof_edges"));
    GIANT_CHECK(f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "flat"}}).value.contains("no_roof_edges"));
    // With strips beside them, two of a length and one not: the two, never the odd ones; one weighed 0 is not laid.
    write_box(f.folder / "Roof_Edge_A.glb", {0, 0, 0}, {4, 0.2f, 0.1f});
    write_box(f.folder / "Roof_Edge_B.glb", {0, 0, 0}, {4, 0.2f, 0.1f});
    write_box(f.folder / "Roof_Edge_C.glb", {0, 0, 0}, {2, 0.2f, 0.1f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}}).ok);
    std::set<std::string> seen;
    for (int i = 0; i < 6; ++i) {
        const double x = 40.0 * (i + 1);
        const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", {at(x, 0, 0), at(x + 12, 0, 0), at(x + 12, 0, 8), at(x, 0, 8)}}, {"roof", "hip"}});
        GIANT_CHECK(r.ok && !r.value.contains("no_roof_edges"));
        for (const std::string& k : edges_in(r)) seen.insert(k.substr(0, k.find(" cut ")));
    }
    GIANT_CHECK(seen == (std::set<std::string>{"art: roof_edge Roof_Edge_A", "art: roof_edge Roof_Edge_B"}));
    // A kit by hand (its body behind its origin: turned), in a grey box, which has no edge of its own.
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    GIANT_CHECK(edges_in(f.run("build_building", {{"set", "grey box"}, {"points", plain}})).empty());
    world::Kit kit;
    kit.name = "my gutter";
    world::KitPiece bar;
    bar.name = "bar";
    bar.shape = world::Shape::cube;
    bar.transform.position = {2.0, 0.1, -0.1};
    bar.transform.scale = {4.0f, 0.2f, 0.2f};
    kit.pieces.push_back(bar);
    f.state.scene.kits.push_back(kit);
    for (world::BuildingSet& s : f.state.scene.building_sets) {
        if (s.name != "grey box") continue;
        s.pieces.push_back({BuildingRole::roof_edge, "", "my gutter", 1.0f});
        const std::vector<RoofEdgePiece> pieces = roof_edge_pieces(f.state, s, false);
        GIANT_CHECK(pieces.size() == usize{1} && pieces[0].turned);
    }
    GIANT_CHECK(!edges_in(f.run("build_building", {{"set", "grey box"}, {"points", plain}, {"roof", "gable"}})).empty());
}

GIANT_TEST("building roof edges: an end cap never tiles an eave, a file gone is named, no file is read for a house without a roof, the tool keeps the switch") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    write_box(f.folder / "Gutter_Bit.glb", {0, -0.15f, 0}, {1, 0, 0.12f});       // short, first by name

    write_box(f.folder / "Gutter_End.glb", {0, -0.15f, 0}, {4, 0, 0.12f});       // as long, but an end
    write_box(f.folder / "Gutter_Straight.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const Json plain = {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)};
    const std::string gutter = path_to_utf8(f.folder / "Gutter_Straight.glb");
    GIANT_CHECK(f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "none"}}).ok);
    GIANT_CHECK(f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "flat"}, {"overhang", 0}}).ok);
    GIANT_CHECK(std::none_of(f.state.scene.building_sets[0].pieces.begin(), f.state.scene.building_sets[0].pieces.end(), [&](const world::BuildingPiece& p) {
        return p.role == BuildingRole::roof_edge && f.meshes.find(p.mesh) != nullptr;
    }));
    const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "gable"}});
    GIANT_CHECK(r.ok);
    usize edges = 0;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "roof_edge") continue;
        ++edges;
        GIANT_CHECK(e.kit.starts_with("art: roof_edge Gutter_Straight"));
    }
    GIANT_CHECK(edges >= usize{6} && edges <= usize{8});
    // Its file gone (a set of its own, never read): the build stands, and the file is named.
    write_box(f.folder / "Fascia_Gone.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    for (world::BuildingSet& s : f.state.scene.building_sets) {
        std::erase_if(s.pieces, [](const world::BuildingPiece& p) { return p.role == BuildingRole::roof_edge; });
        s.pieces.push_back({BuildingRole::roof_edge, path_to_utf8(f.folder / "Fascia_Gone.glb"), "", 1.0f});
    }
    std::filesystem::remove(f.folder / "Fascia_Gone.glb");
    const ai::CommandResult gone = f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "gable"}});
    GIANT_CHECK(gone.ok && gone.value.contains("no_roof_edges") && gone.value["no_roof_edges"].get<std::string>().starts_with("Fascia_Gone: "));
    // And beside a good gutter: that runs along the eaves, and the board missing on the slanting ends is told.
    for (world::BuildingSet& s : f.state.scene.building_sets) s.pieces.push_back({BuildingRole::roof_edge, gutter, "", 1.0f});
    const ai::CommandResult half = f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "gable"}});
    GIANT_CHECK(half.ok && half.value.contains("no_roof_edges") && half.value["no_roof_edges"].get<std::string>().starts_with("only its gutter: Fascia_Gone: "));
    GIANT_CHECK(!f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", "hip"}}).value.contains("no_roof_edges"));
    register_viewport_commands(f.commands, f.state);
    const ai::CommandResult t = f.run("set_viewport_tool", {{"build_roof_edges", false}});
    GIANT_CHECK(t.ok && t.value["build_roof_edges"] == false && !f.state.tool.build_roof_edges);
}

GIANT_TEST("building roof edges: one swapped for another keeps its length, back and top, its outer side out, and comes back exactly") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    write_box(f.folder / "Gutter_A.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    write_box(f.folder / "Gutter_B.glb", {0, 0, -0.3f}, {3, 0.25f, 0}); // its body the other side, deeper, taller, shorter
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", {at(0, 0, 0), at(13.3, 0, 0), at(13.3, 0, 7.1), at(0, 0, 7.1)}}, {"roof", "hip"}});
    GIANT_CHECK(r.ok);
    std::vector<world::EntityId> ids;
    for (const Json& id : r.value["ids"]) {
        if (f.state.scene.find(id.get<world::EntityId>())->name == "roof_edge") ids.push_back(id.get<world::EntityId>());
    }
    GIANT_CHECK(ids.size() >= usize{8});
    const auto boxes = [&] {
        std::vector<WorldBox> out;
        for (const world::EntityId id : ids) out.push_back(*entity_box(f.state.scene, &f.meshes, *f.state.scene.find(id)));
        return out;
    };
    const std::vector<WorldBox> a = boxes();
    GIANT_CHECK(f.run("swap_building_pieces", {{"ids", ids}}).ok);
    const std::vector<WorldBox> b = boxes();
    for (usize i = 0; i < ids.size(); ++i) {
        GIANT_CHECK(f.state.scene.find(ids[i])->kit.starts_with("art: roof_edge Gutter_B"));
        GIANT_CHECK_NEAR(b[i].hi.y, a[i].hi.y, 2e-3);
        // Only its outer face moves (0.3 m deep for 0.12), and that away from the house.
        const DVec3 lo = a[i].lo - b[i].lo, hi = b[i].hi - a[i].hi;
        const DVec3 mid = (a[i].lo + a[i].hi) * 0.5;
        const double out[4] = {lo.x, hi.x, lo.z, hi.z};
        const double far[4] = {-mid.x, mid.x - 13.3, -mid.z, mid.z - 7.1};
        const usize side = static_cast<usize>(std::max_element(std::begin(far), std::end(far)) - std::begin(far));
        for (usize k = 0; k < 4; ++k) GIANT_CHECK_NEAR(out[k], k == side ? 0.18 : 0.0, 3e-3);
    }
    GIANT_CHECK(f.commands.undo());
    const std::vector<WorldBox> undone = boxes();
    GIANT_CHECK(f.run("swap_building_pieces", {{"ids", ids}}).ok && f.run("swap_building_pieces", {{"ids", ids}}).ok);
    const std::vector<WorldBox> back = boxes();
    for (usize i = 0; i < ids.size(); ++i) {
        for (const WorldBox& box : {undone[i], back[i]}) GIANT_CHECK(length(box.lo - a[i].lo) < 2e-3 && length(box.hi - a[i].hi) < 2e-3);
    }
}

namespace {

// A placed roof edge as it stands: its box's corner at the back's top, and along it, out of the house and down.
struct Laid {
    DVec3 from, along, out, down; // (each as long as the box)
    world::EntityId id = 0;
    bool holds(const DVec3& p, double by) const {
        const DVec3 d = p - from;
        for (const DVec3* a : {&along, &out, &down}) {
            const double n = std::sqrt(a->x * a->x + a->y * a->y + a->z * a->z), t = (d.x * a->x + d.y * a->y + d.z * a->z) / n;
            if (t < -by || t > n + by) return false;
        }
        return true;
    }
};
std::vector<Laid> laid_edges(Fixture& f, const Json& ids, const std::vector<RoofEdgePiece>& pieces) {
    std::vector<Laid> out;
    for (const Json& id : ids) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "roof_edge") continue;
        const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
        GIANT_CHECK(piece.has_value());
        if (!piece) continue;
        const auto q = std::find_if(pieces.begin(), pieces.end(), [&](const RoofEdgePiece& r) { return r.variant == piece->variant; });
        GIANT_CHECK(q != pieces.end());
        if (q == pieces.end()) continue;
        const double by = static_cast<double>(piece->by.x);
        const auto turned = [&](double x, double y, double z) {
            const Vec3 r = rotate(e.transform.rotation, Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)});
            return DVec3{r.x, r.y, r.z};
        };
        const double deep = q->hi.z - q->lo.z;
        out.push_back({e.transform.position + turned(q->lo.x * by, q->hi.y, q->turned ? q->hi.z : q->lo.z), turned((q->hi.x - q->lo.x) * by, 0, 0),
                       turned(0, 0, q->turned ? -deep : deep), turned(0, q->lo.y - q->hi.y, 0), e.id});
    }
    return out;
}
void write_art(Fixture& f, const char* edge, const Vec3& lo, const Vec3& hi) {
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    if (edge != nullptr) write_box(f.folder / edge, lo, hi);
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}}).ok);
}

} // namespace

GIANT_TEST("building roof edges: boards run up a gable's slanting ends, flush with the tiles, unbroken from eave to ridge, and close its corners") {
    struct Make {
        Vec3 lo, hi;
    };
    const Make makes[] = {{{0, -0.15f, 0}, {4, 0, 0.12f}}, {{0, -0.15f, -0.12f}, {4, 0, 0}}, {{-1.5f, 0, -0.06f}, {1.5f, 0.15f, 0.06f}}, {{0, 0, 0}, {0.12f, 0.15f, 4}}};
    struct House {
        double a, b, pitch, past, turned;
        bool back;
    };
    const House houses[] = {{12, 8, 35, 0.4, 0, false}, {13.3, 7.1, 25, 0.4, 33, true}, {12, 8, 60, 0.4, -71, false}, {4, 4, 35, 0.05, 0, false}, {8, 21, 5, 2.0, 12, true}, {8, 12, 75, 0.4, 0, false}};
    for (const Make& make : makes) {
        Fixture f;
        write_art(f, "Fascia.glb", make.lo, make.hi);
        const std::vector<RoofEdgePiece> pieces = roof_edge_pieces(f.state, f.state.scene.building_sets[0], true, nullptr, RoofEdgeOn::slopes);
        GIANT_CHECK(pieces.size() == usize{1});
        for (usize n = 0; n < std::size(houses); ++n) {
            const House& h = houses[n];
            const double x0 = 100.0 * static_cast<double>(n), turn = h.turned * 3.14159265358979323846 / 180.0;
            const auto world_point = [&](double x, double z) { return at(x0 + x * std::cos(turn) - z * std::sin(turn), 0, x * std::sin(turn) + z * std::cos(turn)); };
            const auto flat_local = [&](const DVec3& d) { return DVec3{d.x * std::cos(turn) + d.z * std::sin(turn), d.y, -d.x * std::sin(turn) + d.z * std::cos(turn)}; };
            Json rect = {world_point(0, 0), world_point(h.a, 0), world_point(h.a, h.b), world_point(0, h.b)};
            if (h.back) rect = {rect[0], rect[3], rect[2], rect[1]};
            const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", rect}, {"roof", "gable"}, {"pitch", h.pitch}, {"overhang", h.past}});
            GIANT_CHECK(r.ok && !r.value.contains("no_roof_edges"));
            if (!r.ok) continue;
            // In the house's frame: u along its ridge, t across it from the ridge, y up.
            const bool ridge_x = h.a >= h.b;
            const double length = ridge_x ? h.a : h.b;
            const auto house = [&](const DVec3& p) {
                const DVec3 q = flat_local(p - DVec3{x0, 0, 0});
                return ridge_x ? DVec3{q.x, q.y, q.z - h.b * 0.5} : DVec3{q.z, q.y, q.x - h.a * 0.5};
            };
            double ridge_y = -1e9, eave_y = 1e9, lo_u = 1e9, hi_u = -1e9;
            for (const Json& id : r.value["ids"]) {
                const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
                if (e.name != "roof") continue;
                const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
                for (int c = 0; piece && c < 4; ++c) {
                    const Vec3 t = rotate(e.transform.rotation, Vec3{c & 1 ? 4.0f * piece->by.x : 0.0f, 0.0f, c & 2 ? 4.0f * piece->by.z : 0.0f});
                    const DVec3 p = house(e.transform.position + DVec3{t.x, t.y, t.z});
                    ridge_y = std::max(ridge_y, p.y);
                    eave_y = std::min(eave_y, p.y);
                    lo_u = std::min(lo_u, p.x);
                    hi_u = std::max(hi_u, p.x);
                }
            }
            const double slope = h.pitch * 3.14159265358979323846 / 180.0;
            double sum[2][2] = {}, eave_lo = 1e9, eave_hi = -1e9;
            usize level = 0;
            const std::vector<Laid> edges = laid_edges(f, r.value["ids"], pieces);
            for (const Laid& l : edges) {
                const DVec3 from = house(l.from), to = house(l.from + l.along), front = house(l.from + l.out), under = house(l.from + l.down);
                if (std::abs(from.y - to.y) < 1e-3) {
                    ++level;
                    eave_lo = std::min({eave_lo, from.x, to.x});
                    eave_hi = std::max({eave_hi, from.x, to.x});
                    continue;
                }
                const bool far = (from.x + to.x) * 0.5 > length * 0.5;
                // Its top edge in the tiles' top, its back on their end (a centimetre in), its outer side away from the house.
                for (const DVec3& p : {from, to}) {
                    GIANT_CHECK_NEAR(p.y, ridge_y - std::abs(p.z) * std::tan(slope), 4e-3);
                    const double out = far ? p.x - hi_u : lo_u - p.x;
                    GIANT_CHECK(out > -0.0115 && out < -0.0045);
                    GIANT_CHECK(p.y > eave_y - 3e-3);
                }
                GIANT_CHECK_NEAR(far ? front.x - from.x : from.x - front.x, 0.12, 2e-3);
                GIANT_CHECK(under.y < from.y - 0.15 * std::cos(slope) + 2e-3);
                sum[far][from.z + to.z > 0.0] += std::sqrt((to.z - from.z) * (to.z - from.z) + (to.y - from.y) * (to.y - from.y));
            }
            GIANT_CHECK(level > usize{0});
            // All of each slanting line, once: sampled from eave to ridge. (Over 45 degrees they stop short of it, by what
            // keeps each one's square end out of the air over the other.)
            const double short_by = std::max(0.0, -0.15 / std::tan(2.0 * slope));
            for (const Laid& l : edges) {
                for (const DVec3& p : {l.from, l.from + l.along}) {
                    const DVec3 top = house(p), end = house(p + l.down);
                    GIANT_CHECK(end.y < ridge_y - std::abs(end.z) * std::tan(slope) + 4e-3 && top.y < ridge_y + 4e-3);
                }
            }
            for (int far = 0; far < 2; ++far) {
                for (int half = 0; half < 2; ++half) {
                    GIANT_CHECK_NEAR(sum[far][half], (ridge_y - eave_y) / std::sin(slope) - short_by, 5e-3);
                }
            }
            for (int far = 0; far < 2; ++far) {
                for (int k = -50; k <= 50; ++k) {
                    const double reach = (ridge_y - eave_y) / std::tan(slope) - 0.02, t = reach * k / 50.0;
                    if (std::abs(t) < short_by * std::cos(slope) + 0.01 * std::sin(slope) && short_by > 0.0) continue;
                    // (Just under the top, in the middle of its depth.)
                    const DVec3 p{far != 0 ? hi_u + 0.05 : lo_u - 0.05, ridge_y - std::abs(t) * std::tan(slope) - 0.01 / std::cos(slope), t};
                    usize in = 0;
                    for (const Laid& l : edges) {
                        Laid m = l;
                        const DVec3 o = house(l.from);
                        const auto dir = [&](const DVec3& d) { return house(l.from + d) - o; };
                        m.from = o;
                        m.along = dir(l.along);
                        m.out = dir(l.out);
                        m.down = dir(l.down);
                        in += m.holds(p, 1.5e-3);
                    }
                    GIANT_CHECK(in >= usize{1});
                }
            }
            // The eaves' run covers the ends of those that come down to it, and no more.
            GIANT_CHECK_NEAR(eave_lo, lo_u - 0.118, 4e-3);
            GIANT_CHECK_NEAR(eave_hi, hi_u + 0.118, 4e-3);
        }
    }
}

GIANT_TEST("building roof edges: a board runs round a flat roof of any outline without a gap, no tile stands out through it") {
    struct Outline {
        const char* what;
        std::vector<std::pair<double, double>> at;
        bool right; // every corner at right angles: no two boards in one place
    };
    std::vector<std::pair<double, double>> round;
    for (int i = 0; i < 9; ++i) round.emplace_back(10.0 + 10.0 * std::cos(i * 0.69813170079773), 10.0 + 10.0 * std::sin(i * 0.69813170079773));
    const Outline outlines[] = {{"rectangle", {{0, 0}, {12, 0}, {12, 8}, {0, 8}}, true},
                                {"off the module", {{0, 0}, {13.3, 0}, {13.3, 7.1}, {0, 7.1}}, true},
                                {"tiny", {{0, 0}, {2.5, 0}, {2.5, 1.3}, {0, 1.3}}, true},
                                {"L", {{0, 0}, {16, 0}, {16, 8}, {8, 8}, {8, 16}, {0, 16}}, true},
                                {"U with points along its sides", {{0, 0}, {4, 0}, {4, 0}, {20, 0}, {20, 12}, {12, 12}, {12, 4}, {8, 4}, {8, 12}, {4, 12}, {0, 12}, {0, 6}}, true},
                                {"L off the module", {{0, 0}, {15, 0}, {15, 6.3}, {8.9, 6.3}, {8.9, 14.5}, {0, 14.5}}, true},
                                {"T off the module, first side short", {{5, 0}, {7.2, 0}, {7.2, 9.1}, {13, 9.1}, {13, 12}, {0, 12}, {0, 9.1}, {5, 9.1}}, true},
                                {"triangle", {{0, 0}, {16, 0}, {0, 12}}, false},
                                {"cut corner", {{0, 0}, {12, 0}, {16, 4}, {16, 12}, {0, 12}}, false},
                                {"nine sides", round, false},
                                {"arrow", {{0, 0}, {12, 6}, {0, 12}, {4, 6}}, false},
                                {"a long thin slant", {{0, 0}, {30, 0}, {30, 5}, {0, 2}}, false},
                                {"sliver tips", {{0, 0}, {20, 3}, {24, 11}, {3, 4}}, false}};
    Fixture f;
    write_art(f, "Roof_Edge.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    const std::vector<RoofEdgePiece> pieces = roof_edge_pieces(f.state, f.state.scene.building_sets[0], true);
    GIANT_CHECK(pieces.size() == usize{1});
    double x0 = 0.0;
    for (const Outline& o : outlines) {
        for (const double turned : {0.0, 28.0}) {
            for (const bool back : {false, true}) {
                x0 += 60.0;
                const double turn = turned * 3.14159265358979323846 / 180.0;
                std::vector<DVec3> points;
                Json json = Json::array();
                for (const auto& [x, z] : o.at) points.push_back({x0 + x * std::cos(turn) - z * std::sin(turn), 0.0, x * std::sin(turn) + z * std::cos(turn)});
                if (back) std::reverse(points.begin(), points.end());
                for (const DVec3& p : points) json.push_back(at(p.x, p.y, p.z));
                const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", json}, {"roof", "flat"}, {"storeys", 2}});
                GIANT_CHECK(r.ok && !r.value.contains("no_roof_edges"));
                if (!r.ok) continue;
                const std::vector<Laid> edges = laid_edges(f, r.value["ids"], pieces);
                GIANT_CHECK(!edges.empty());
                for (const Laid& l : edges) {
                    GIANT_CHECK(l.from.y > 6.0 + 0.003 && l.from.y < 6.0 + 0.011);
                    GIANT_CHECK(std::abs(l.along.y) < 1e-4 && l.down.y < -0.14);
                }
                // The tiles: over the whole outline and the walls round it, each place under one, none out past the walls.
                struct Tile {
                    DVec3 at;
                    Quat back;
                    double x, z;
                    bool triangle;
                };
                std::vector<Tile> tiles;
                for (const Json& id : r.value["ids"]) {
                    const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
                    if (e.name != "roof" && e.name != "roof_hip") continue;
                    const std::optional<PlacedPiece> piece = building_piece_of(f.state.scene, e);
                    GIANT_CHECK(piece.has_value());
                    if (!piece) continue;
                    GIANT_CHECK_NEAR(e.transform.position.y, 6.003, 1e-4);
                    tiles.push_back({e.transform.position, conjugate(e.transform.rotation), 4.0 * static_cast<double>(piece->by.x), 4.0 * static_cast<double>(piece->by.z), e.name == "roof_hip"});
                }
                usize missing = 0, double_ = 0, outside = 0, looked = 0;
                DVec3 lo{1e9, 0, 1e9}, hi{-1e9, 0, -1e9};
                for (const DVec3& p : points) lo = {std::min(lo.x, p.x), 0, std::min(lo.z, p.z)}, hi = {std::max(hi.x, p.x), 0, std::max(hi.z, p.z)};
                for (int k = 0; k < 20000; ++k) {
                    const DVec3 p{lo.x - 2.0 + (hi.x - lo.x + 4.0) * std::fmod(k * 0.7548776662466927, 1.0), 6.0, lo.z - 2.0 + (hi.z - lo.z + 4.0) * std::fmod(k * 0.5698402909980532, 1.0)};
                    bool in = false;
                    double off = 1e9; // from the outline
                    for (usize i = 0, j = points.size() - 1; i < points.size(); j = i++) {
                        const DVec3 &u = points[i], &v = points[j];
                        const double dx = v.x - u.x, dz = v.z - u.z, n = dx * dx + dz * dz;
                        const double t = n > 0.0 ? std::clamp(((p.x - u.x) * dx + (p.z - u.z) * dz) / n, 0.0, 1.0) : 0.0;
                        off = std::min(off, std::hypot(p.x - u.x - dx * t, p.z - u.z - dz * t));
                        if ((u.z > p.z) != (v.z > p.z) && p.x < (v.x - u.x) * (p.z - u.z) / (v.z - u.z) + u.x) in = !in;
                    }
                    usize any = 0, well = 0;
                    for (const Tile& t : tiles) {
                        const Vec3 d = rotate(t.back, Vec3{static_cast<float>(p.x - t.at.x), 0.0f, static_cast<float>(p.z - t.at.z)});
                        const double x = static_cast<double>(d.x), z = static_cast<double>(d.z);
                        // (How far within it, by its nearest side.)
                        const double by = t.triangle ? std::min({x, z, (1.0 - x / t.x - z / t.z) / std::hypot(1.0 / t.x, 1.0 / t.z)}) : std::min({x, z, t.x - x, t.z - z});
                        any += by > -0.006;
                        well += by > 0.002;
                    }
                    ++looked;
                    missing += (in || off < 0.09) && any == usize{0};
                    double_ += well > usize{1};
                    outside += !in && off > (o.right ? 0.14 : 0.4) && well > usize{0};
                }
                if (missing + double_ + outside != 0) std::printf("    %s turned %.0f back %d: %zu tiles, %zu places bare, %zu twice, %zu outside of %zu\n", o.what, turned, back, tiles.size(), missing, double_, outside, looked);
                GIANT_CHECK(missing == usize{0} && double_ == usize{0} && outside == usize{0});
                GIANT_CHECK(tiles.size() < usize{90});
                // At a sharp corner neither's end comes out through the other's front (in a fork).
                for (const Laid& l : edges) {
                    for (const Laid& m : edges) {
                        const double ln = std::sqrt(l.along.x * l.along.x + l.along.z * l.along.z), mn = std::sqrt(m.along.x * m.along.x + m.along.z * m.along.z);
                        const double with = std::abs(l.along.x * m.along.x + l.along.z * m.along.z) / (ln * mn);
                        if (&l == &m || with > 0.99 || with < 0.1) continue;
                        for (const DVec3& p : {l.from, l.from + l.along}) { // its back's ends, where they are within a board's depth over m
                            const DVec3 d = p - m.from;
                            const double on = (d.x * m.along.x + d.z * m.along.z) / mn, out = (d.x * m.out.x + d.z * m.out.z) / 0.12;
                            if (on > 0.0 && on < mn && out > 0.0) GIANT_CHECK(out < 0.123 || out > 1.0);
                        }
                    }
                }
                // A line round the outline in the middle of the boards' depth: every point of it is in one.
                std::vector<DVec3> line;
                for (usize i = 0; i < points.size(); ++i) {
                    const DVec3 d = points[(i + 1) % points.size()] - points[i];
                    if (std::abs(d.x) + std::abs(d.z) > 1e-6) line.push_back(points[i]);
                }
                double area = 0.0;
                for (usize i = 0; i < line.size(); ++i) {
                    const DVec3 a = line[i] - line[0], b = line[(i + 1) % line.size()] - line[0];
                    area += a.x * b.z - b.x * a.z;
                }
                const auto side = [&](usize i) { // its way, and out of the house
                    const DVec3 d = line[(i + 1) % line.size()] - line[i % line.size()];
                    const double n = std::sqrt(d.x * d.x + d.z * d.z), s = area > 0.0 ? 1.0 : -1.0;
                    return std::pair{DVec3{d.x / n, 0, d.z / n}, DVec3{d.z / n * s, 0, -d.x / n * s}};
                };
                const double mid = 0.1 - 0.01 + 0.06;
                const auto corner = [&](usize i) { // where the lines of sides i-1 and i meet
                    const usize before = (i + line.size() - 1) % line.size();
                    const auto [ea, oa] = side(before);
                    const auto [eb, ob] = side(i);
                    const DVec3 p = line[i] + oa * mid, q = line[i] + ob * mid;
                    const double cross = ea.x * eb.z - ea.z * eb.x;
                    if (std::abs(cross) < 1e-6) return q;
                    const double t = ((q.x - p.x) * eb.z - (q.z - p.z) * eb.x) / cross;
                    return p + ea * t;
                };
                usize bare = 0, twice = 0, samples = 0;
                for (usize i = 0; i < line.size(); ++i) {
                    DVec3 a = corner(i), b = corner((i + 1) % line.size());
                    const DVec3 d = b - a;
                    const int n = std::max(2, static_cast<int>(std::sqrt(d.x * d.x + d.z * d.z) / 0.03));
                    for (int k = 0; k < n; ++k) {
                        DVec3 p = a + d * ((k + 0.37) / n);
                        p.y = 6.0 - 0.05;
                        usize in = 0, well = 0;
                        for (const Laid& l : edges) {
                            in += l.holds(p, 1e-3);
                            well += l.holds(p, -2e-3);
                        }
                        ++samples;
                        bare += in == usize{0};
                        twice += well > usize{1};
                    }
                }
                if (bare != 0 || (o.right && twice != 0)) std::printf("    %s turned %.0f back %d: %zu bare, %zu twice of %zu\n", o.what, turned, back, bare, twice, samples);
                GIANT_CHECK(bare == usize{0});
                GIANT_CHECK(!o.right || twice == usize{0});
            }
        }
    }
}

GIANT_TEST("building roof edges: a gutter never climbs, comes first at the eaves, houses wall to wall keep their ends bare, too many pieces leave them out") {
    Fixture f;
    write_box(f.folder / "Gutter.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    write_art(f, nullptr, {}, {});
    const Json plain = {at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)};
    const auto count = [&](const ai::CommandResult& r) { // level and slanting, by kit
        std::map<std::string, std::pair<usize, usize>> out;
        GIANT_CHECK(r.ok);
        if (!r.ok) return out;
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name != "roof_edge") continue;
            auto& [level, slanting] = out[e.kit.substr(0, e.kit.find(" cut "))];
            ++(std::abs(rotate(e.transform.rotation, Vec3{1, 0, 0}).y) < 1e-3f ? level : slanting);
        }
        return out;
    };
    const auto build = [&](const char* roof, double overhang = 0.4) { return f.run("build_building", {{"set", "art"}, {"points", plain}, {"roof", roof}, {"overhang", overhang}}); };
    const std::string gutter = "art: roof_edge Gutter", fascia = "art: roof_edge Fascia";
    auto got = count(build("gable"));
    GIANT_CHECK(got.size() == usize{1} && got[gutter].first > usize{0} && got[gutter].second == usize{0});
    GIANT_CHECK(count(build("flat"))[gutter].first > usize{0}); // (round a flat roof, with nothing better)
    write_art(f, "Fascia.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    got = count(build("gable"));
    GIANT_CHECK(got[gutter].first > usize{0} && got[gutter].second == usize{0} && got[fascia].first == usize{0} && got[fascia].second > usize{0});
    got = count(build("flat"));
    GIANT_CHECK(got[gutter].first == usize{0} && got[fascia].first > usize{0});
    got = count(build("hip"));
    GIANT_CHECK(got[gutter].first > usize{0} && got.size() == usize{1});
    got = count(build("gable", 0.0));
    GIANT_CHECK(got[gutter].first > usize{0} && got.size() == usize{1});
    GIANT_CHECK(count(build("flat", 0.0)).empty());
    // A slanting one swapped for the gutter and back stands where it stood.
    const ai::CommandResult r = build("gable");
    std::vector<world::EntityId> ids;
    std::vector<WorldBox> was;
    for (const Json& id : r.value["ids"]) {
        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
        if (e.name != "roof_edge" || std::abs(rotate(e.transform.rotation, Vec3{1, 0, 0}).y) < 1e-3f) continue;
        ids.push_back(e.id);
        was.push_back(*entity_box(f.state.scene, &f.meshes, e));
    }
    GIANT_CHECK(!ids.empty());
    for (int k = 0; k < 2; ++k) {
        GIANT_CHECK(f.run("swap_building_pieces", {{"ids", ids}}).ok);
        for (usize i = 0; i < ids.size(); ++i) {
            const WorldBox now = *entity_box(f.state.scene, &f.meshes, *f.state.scene.find(ids[i]));
            GIANT_CHECK(length(now.lo - was[i].lo) < 3e-3 && length(now.hi - was[i].hi) < 3e-3);
        }
    }
    // No room for them: the house as it was without, and that is told.
    const world::BuildingSet& set = f.state.scene.building_sets[0];
    const std::vector<RoofEdgePiece> edges = roof_edge_pieces(f.state, set, true), slopes = roof_edge_pieces(f.state, set, true, nullptr, RoofEdgeOn::slopes);
    const std::vector<DVec3> points = {{0, 0, 0}, {12, 0, 0}, {12, 0, 8}, {0, 0, 8}};
    for (const RoofKind roof : {RoofKind::flat, RoofKind::gable, RoofKind::automatic}) {
        const auto plan = [&](usize most, bool with) {
            return plan_building(set, points, 2, true, roof, 35.0f, most, 0.0, 2, true, false, false, 0.15, 0.4, with ? std::span<const RoofEdgePiece>(edges) : std::span<const RoofEdgePiece>{},
                                 with ? std::span<const RoofEdgePiece>(slopes) : std::span<const RoofEdgePiece>{});
        };
        const usize bare = plan(20000, false).places.size(), full = plan(20000, true).places.size();
        GIANT_CHECK(full > bare);
        for (usize most = bare; most <= full; ++most) {
            const BuildingPlan p = plan(most, true);
            GIANT_CHECK(p.problem.empty() && p.no_room_for_edges == (most < full) && p.places.size() == (most < full ? bare : full));
        }
        GIANT_CHECK(!plan(bare - 1, true).problem.empty());
    }
}

GIANT_TEST("building roof edges: boards of two depths close a notch, walls without a thickness and a side run back over itself keep theirs, a ridge runs over them") {
    world::BuildingSet set;
    set.name = "plain";
    set.width = 4.0f;
    set.height = 3.0f;
    for (const float thickness : {0.0f, 0.2f}) {
        set.thickness = thickness;
        set.pieces = {{BuildingRole::wall, "", "wall", 1.0f}, {BuildingRole::floor, "", "floor", 1.0f}, {BuildingRole::roof, "", "roof", 1.0f},
                      {BuildingRole::roof_edge, "", "deep", 1.0f}, {BuildingRole::roof_edge, "", "thin", 1.0f}, {BuildingRole::roof_ridge, "", "ridge", 1.0f}};
        std::vector<RoofEdgePiece> edges(2);
        edges[0].lo = edges[1].lo = {0, -0.15, 0};
        edges[0].hi = {4, 0, 0.12};
        edges[1].hi = {4, 0, 0.09};
        edges[1].variant = 1;
        const auto plan = [&](const std::vector<DVec3>& points, RoofKind roof) {
            return plan_building(set, points, 1, true, roof, 35.0f, 20000, 0.0, 0, false, false, false, 0.15, 0.4, edges, edges);
        };
        const BuildingPlan back = plan({{0, 0, 0}, {12, 0, 0}, {20, 0, 0}, {12, 0, 0}, {12, 0, 8}, {0, 0, 8}}, RoofKind::flat);
        GIANT_CHECK(back.problem.empty() && !back.no_room_for_edges);
        GIANT_CHECK(std::any_of(back.places.begin(), back.places.end(), [](const PiecePlace& p) { return p.role == BuildingRole::roof_edge; }));
        // The notch of an L at (8, 8), at many places so either depth butts: no slot before the wall.
        for (int k = 0; k < 40; ++k) {
            const double x0 = 30.0 * k;
            const BuildingPlan l = plan({{x0, 0, 0}, {x0 + 16, 0, 0}, {x0 + 16, 0, 8}, {x0 + 8, 0, 8}, {x0 + 8, 0, 16}, {x0, 0, 16}}, RoofKind::flat);
            const double face = thickness > 0.0f ? 0.09 : 0.0;
            for (double t = 0.001; t < 1.0; t += 0.004) {
                usize in_x = 0, in_z = 0; // a hair before each wall's face, going out of the corner
                for (const PiecePlace& p : l.places) {
                    if (p.role != BuildingRole::roof_edge) continue;
                    const Quat q = quat_from_euler({0.0f, p.yaw, 0.0f});
                    const auto holds = [&](double x, double z) {
                        const Vec3 d = rotate(conjugate(q), Vec3{static_cast<float>(x - p.at.x), 0.0f, static_cast<float>(z - p.at.z)});
                        return d.x > -1e-3f && d.x < 4.0f * p.stretch + 1e-3f && d.z > -1e-3f && d.z < static_cast<float>(edges[p.variant.value_or(0)].hi.z) + 1e-3f;
                    };
                    in_x += holds(x0 + 8 + face + t, 8 + face + 0.003);
                    in_z += holds(x0 + 8 + face + 0.003, 8 + face + t);
                }
                GIANT_CHECK(in_x > usize{0} && in_z > usize{0});
            }
        }
        const BuildingPlan gable = plan({{0, 0, 0}, {12, 0, 0}, {12, 0, 8}, {0, 0, 8}}, RoofKind::gable);
        double ridge_lo = 1e9, ridge_hi = -1e9, board_lo = 1e9, board_hi = -1e9;
        for (const PiecePlace& p : gable.places) {
            if (p.role == BuildingRole::roof_ridge) {
                ridge_lo = std::min(ridge_lo, p.at.x);
                ridge_hi = std::max(ridge_hi, p.at.x + 4.0 * static_cast<double>(p.stretch));
            } else if (p.role == BuildingRole::roof_edge && p.turn) {
                board_lo = std::min(board_lo, p.at.x);
                board_hi = std::max(board_hi, p.at.x);
            }
        }
        GIANT_CHECK(ridge_lo < board_lo - 0.12 && ridge_hi > board_hi + 0.12);
        GIANT_CHECK(ridge_lo > board_lo - 0.15 && ridge_hi < board_hi + 0.15);
    }
}

GIANT_TEST("building roof edges stand: simulated, boards hold up a gable's ends and round a flat roof, and a blast takes some") {
    BreakFixture f;
    write_boxes(f.folder / "Roof.glb", {{{0, -0.15f, 0}, {4, 0, 4}}});
    write_boxes(f.folder / "Fascia.glb", {{{0, -0.15f, 0}, {4, 0, 0.12f}}});
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}}).ok);
    std::vector<world::EntityId> edges;
    const Json outlines[] = {{at(0, 0, 0), at(12, 0, 0), at(12, 0, 8), at(0, 0, 8)}, {at(30, 0, 0), at(46, 0, 0), at(46, 0, 8), at(38, 0, 8), at(38, 0, 16), at(30, 0, 16)},
                              {at(60, 0, 0), at(71, 0, 0), at(75, 0, 5), at(75, 0, 12), at(60, 0, 9)}};
    usize triangles = 0;
    for (const Json& points : outlines) {
        const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", points}});
        GIANT_CHECK(r.ok && r.value["roof"] == (&points == &outlines[0] ? "gable" : "flat"));
        for (const Json& id : r.value["ids"]) {
            if (f.state.scene.find(id.get<world::EntityId>())->name == "roof_edge") edges.push_back(id.get<world::EntityId>());
            if (&points != &outlines[2] || !f.state.scene.find(id.get<world::EntityId>())->name.starts_with("roof")) continue;
            // (And a flat roof's tiles and triangles along slanting walls hold too.)
            triangles += f.state.scene.find(id.get<world::EntityId>())->name == "roof_hip";
            if (f.state.scene.find(id.get<world::EntityId>())->name != "roof_edge") edges.push_back(id.get<world::EntityId>());
        }
    }
    GIANT_CHECK(triangles >= usize{3});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frames(240);
    usize down = 0;
    for (const world::EntityId id : edges) down += f.down(id);
    GIANT_CHECK(down == usize{0});
    for (const Json& where : {at(-0.9, 4.2, 4.0), at(38.0, 2.9, -0.7)}) {
        usize before = 0, after = 0;
        for (const world::EntityId id : edges) before += f.down(id);
        GIANT_CHECK(f.run("explode", {{"position", where}, {"kilograms", 3}}).ok);
        f.frames(180);
        for (const world::EntityId id : edges) after += f.down(id);
        std::printf("    %zu boards, %zu pieces down after 3 kg\n", edges.size(), after - before);
        GIANT_CHECK(after > before);
    }
}

// (That they touch the tiles is the placing test's to say: what is built hanging in the air stands as built.)
GIANT_TEST("building roof edges stand: simulated, gutters hold on gable and hip eaves, steep and at the walls, and a blast takes some") {
    for (const double pitch : {15.0, 35.0, 60.0}) {
        for (const double past : {0.0, 0.4, 1.0}) {
            BreakFixture f;
            write_boxes(f.folder / "Roof.glb", {{{0, -0.15f, 0}, {4, 0, 4}}});
            write_boxes(f.folder / "Gutter.glb", {{{0, -0.15f, 0}, {4, 0, 0.12f}}});
            GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}, {"replace", true}}).ok);
            std::vector<world::EntityId> edges;
            for (const char* roof : {"gable", "hip"}) {
                const double x = roof[0] == 'g' ? 0.0 : 30.0;
                const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", {at(x, 0, 0), at(x + 12, 0, 0), at(x + 12, 0, 8), at(x, 0, 8)}}, {"roof", roof}, {"pitch", pitch}, {"overhang", past}});
                GIANT_CHECK(r.ok);
                for (const Json& id : r.value["ids"]) {
                    if (f.state.scene.find(id.get<world::EntityId>())->name == "roof_edge") edges.push_back(id.get<world::EntityId>());
                }
            }
            GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
            f.frames(240);
            usize down = 0;
            for (const world::EntityId id : edges) down += f.down(id);
            GIANT_CHECK(down == usize{0});
            GIANT_CHECK(f.run("explode", {{"position", {6.0, 2.6, -0.6}}, {"kilograms", 3}}).ok);
            f.frames(180);
            usize after = 0;
            for (const world::EntityId id : edges) after += f.down(id);
            std::printf("    %.0f degrees, %.1f m past: %zu gutters, %zu pieces down by themselves, %zu after 3 kg\n", pitch, past, edges.size(), down, after);
            GIANT_CHECK(after > usize{0});
        }
    }
}

GIANT_TEST("building roof edges stress: a town of 300 roofs with gutters shares their cut kits") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(f.folder / "Floor.glb", {0, -0.2f, 0}, {4, 0, 4});
    write_box(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4});
    write_mapped(f.folder / "Gutter_A.glb", {0, -0.15f, 0}, {4, 0, 0.12f}, false, 1.0f, 0.15f);
    write_mapped(f.folder / "Gutter_B.glb", {0, -0.15f, 0}, {4, 0, 0.12f}, false, 1.0f, 0.15f);
    GIANT_CHECK(f.run("make_building_set", {{"name", "art"}, {"folder", path_to_utf8(f.folder)}}).ok);
    usize edges = 0;
    std::set<std::string> kits;
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {
        const double x = 40.0 * (i % 20), z = 40.0 * (i / 20);
        const double a = 8.0 + 4.0 * (i % 4), b = 8.0 + 4.0 * (i % 3);
        const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", {at(x, 0, z), at(x + a, 0, z), at(x + a, 0, z + b), at(x, 0, z + b)}}, {"roof", i % 2 ? "hip" : "gable"}, {"pitch", 25 + 5 * (i % 5)}});
        GIANT_CHECK(r.ok);
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name != "roof_edge") continue;
            ++edges;
            kits.insert(e.kit);
        }
    }
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::printf("  300 roofs, %zu edge pieces of %zu kits, %zu kits in all: %.2f s\n", edges, kits.size(), f.state.scene.kits.size(), took);
    GIANT_CHECK(edges > usize{1500});
    // (Two files whole; a gable's cuts are the module's sixteenths, a hip's one or two a footprint and pitch.)
    GIANT_CHECK(kits.size() <= usize{80});
}

GIANT_TEST("building roof edges stress: a town of 300 gables and flat roofs with boards shares their cut kits") {
    Fixture f;
    write_art(f, "Fascia.glb", {0, -0.15f, 0}, {4, 0, 0.12f});
    usize edges = 0;
    std::set<std::string> kits;
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {
        const double x = 40.0 * (i % 20), z = 40.0 * (i / 20);
        const double a = 8.0 + 4.0 * (i % 4), b = 8.0 + 4.0 * (i % 3);
        const ai::CommandResult r = f.run("build_building", {{"set", "art"}, {"points", {at(x, 0, z), at(x + a, 0, z), at(x + a, 0, z + b), at(x, 0, z + b)}}, {"roof", i % 2 ? "flat" : "gable"}, {"pitch", 25 + 5 * (i % 5)}});
        GIANT_CHECK(r.ok);
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name != "roof_edge") continue;
            ++edges;
            kits.insert(e.kit);
        }
    }
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::printf("  300 roofs, %zu edge pieces of %zu kits, %zu kits in all: %.2f s\n", edges, kits.size(), f.state.scene.kits.size(), took);
    GIANT_CHECK(edges > usize{3000});
    GIANT_CHECK(kits.size() <= usize{40});
}

GIANT_TEST("building floors at slanting walls: triangles sawn from a tile end them at the walls, one picture over them and the flat roof") {
    Fixture f;
    write_box(f.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_mapped(f.folder / "Floor.glb", {0, -0.25f, 0}, {4, 0, 4}, true, 4.0f, 4.0f / 3.0f);
    write_mapped(f.folder / "Roof.glb", {0, -0.15f, 0}, {4, 0, 4}, true, 2.0f, 4.0f);
    GIANT_CHECK(f.run("make_building_set", {{"name", "s"}, {"folder", path_to_utf8(f.folder)}}).ok);
    // (Corners off the module's lines, slants both ways, one of them long and flat.)
    const std::vector<std::vector<DVec3>> outlines = {{{0, 0, 0}, {12, 0, 0}, {12, 0, 6}, {8, 0, 9.5}, {6, 0, 9.5}, {6, 0, 13}, {0, 0, 13}},
                                                      {{0, 0, 0}, {16, 0, 0}, {19, 0, 10}, {-5, 0, 12}}};
    double x0 = 0.0;
    for (const std::vector<DVec3>& outline : outlines) {
        x0 += 60.0;
        Json points = Json::array();
        double area = 0.0;
        for (usize i = 0; i < outline.size(); ++i) {
            const DVec3 &a = outline[i], &b = outline[(i + 1) % outline.size()];
            points.push_back(at(x0 + a.x, 0, a.z));
            area += 0.5 * (a.x * b.z - b.x * a.z);
        }
        const ai::CommandResult r = f.run("build_building", {{"set", "s"}, {"points", points}, {"storeys", 2}, {"roof", "flat"}});
        GIANT_CHECK(r.ok);
        if (!r.ok) continue;
        double floor = 0.0, worst = 0.0, out = 0.0;
        usize sawn = 0, looked = 0;
        for (const Json& id : r.value["ids"]) {
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            const bool is_floor = e.name == "floor", is_roof = e.name == "roof" || e.name == "roof_hip";
            if (!is_floor && !is_roof) continue;
            const world::Kit& kit = *f.state.scene.find_kit(e.kit);
            sawn += e.kit.find(" sawn ") != std::string::npos ? usize{1} : usize{0};
            const std::optional<PlacedPiece> of = building_piece_of(f.state.scene, e);
            const world::KitPiece& p = kit.pieces.front();
            const std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
            if (is_floor && e.transform.position.y < 1.0) {
                floor += wedge ? 0.5 * static_cast<double>(wedge->width) * static_cast<double>(wedge->from) : of ? 16.0 * static_cast<double>(of->by.x) * static_cast<double>(of->by.z) : 0.0;
            }
            const MeshLibrary::Mesh* drawn = f.state.meshes->find(p.mesh);
            GIANT_CHECK(drawn != nullptr);
            const std::optional<geometry::ImportResult> made = MeshLibrary::made_import(p.mesh);
            if (!made) continue; // (a whole tile, the file's own)
            for (const geometry::Vertex& v : made->mesh.vertices) {
                if (std::abs(rotate(p.transform.rotation, v.normal).y) < 0.9f) continue;
                const Vec3 in_kit = rotate(p.transform.rotation, v.position);
                const Vec3 t = rotate(e.transform.rotation, Vec3{static_cast<float>(p.transform.position.x) + in_kit.x, 0.0f, static_cast<float>(p.transform.position.z) + in_kit.z});
                const double x = e.transform.position.x + static_cast<double>(t.x) - x0, z = e.transform.position.z + static_cast<double>(t.z);
                const double du = static_cast<double>(v.uv.u) - x / (is_floor ? 4.0 : 2.0), dv = static_cast<double>(v.uv.v) - z / (is_floor ? 4.0 / 3.0 : 4.0);
                worst = std::max({worst, std::abs(du - std::round(du)), std::abs(dv - std::round(dv))});
                ++looked;
                for (usize i = 0; i < outline.size() && is_floor; ++i) { // (outside a side, and beside it)
                    const DVec3 &a = outline[i], &b = outline[(i + 1) % outline.size()];
                    const double n = std::hypot(b.x - a.x, b.z - a.z), along = ((x - a.x) * (b.x - a.x) + (z - a.z) * (b.z - a.z)) / n;
                    const double past = ((z - a.z) * (b.x - a.x) - (x - a.x) * (b.z - a.z)) / -n;
                    if (along > 0.01 && along < n - 0.01 && past < 2.0) out = std::max(out, past);
                }
            }
        }
        std::printf("  %zu sawn, %zu corners, picture off %.4f, floor %.2f of %.2f m2, past the walls %.4f m\n", sawn, looked, worst, floor, area, out);
        GIANT_CHECK(sawn >= 4 && looked > 50);
        for (const Json& id : r.value["ids"]) { // (a triangle looks as its tile, and is as strong)
            const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
            if (e.name != "floor" || !sawn_kit(e.kit)) continue;
            const world::Kit &kit = *f.state.scene.find_kit(e.kit), &tile = *f.state.scene.find_kit("s: floor Floor");
            GIANT_CHECK(kit.pieces.front().material == tile.pieces.front().material && kit.strength == tile.strength && kit.breakable == tile.breakable);
        }
        GIANT_CHECK(worst < 0.01);
        GIANT_CHECK_NEAR(floor, area, 0.02);
        GIANT_CHECK(out < 0.01);
        // Built again the same: no kit made anew. And undone with its kits.
        const usize kits = f.state.scene.kits.size();
        GIANT_CHECK(f.run("build_building", {{"set", "s"}, {"points", points}, {"storeys", 2}, {"roof", "flat"}}).value["kits_made"].empty());
        GIANT_CHECK(f.state.scene.kits.size() == kits);
    }
    while (f.commands.undo()) {}
    GIANT_CHECK(f.state.scene.entities().empty() && f.state.scene.kits.empty());
}

GIANT_TEST("building floors at slanting walls: a house that holds a whole tile keeps its stairs, and no floor goes back to tiles through the walls") {
    world::BuildingSet set;
    set.name = "set";
    set.pieces = {{BuildingRole::wall, "", "wall", 1.0f}, {BuildingRole::floor, "", "floor", 1.0f}, {BuildingRole::roof, "", "roof", 1.0f}, {BuildingRole::stairs, "", "stairs", 1.0f}};
    struct Case {
        const char* what;
        std::vector<DVec3> points;
    };
    const Case cases[] = {{"a corner beside the whole tile", {{0, 0, 0}, {8, 0, 0}, {8, 0, 3}, {0, 0, 7}}},
                          {"an L of half modules", {{0, 0, 0}, {8, 0, 0}, {8, 0, 2}, {4, 0, 2}, {4, 0, 6}, {0, 0, 6}}},
                          {"turned 30 degrees, to the centimetre", {{0, 0, 0}, {6.93, 0, 4.00}, {4.93, 0, 7.46}, {-2.00, 0, 3.46}}},
                          {"a start past half a tile", {{0, 0, 0}, {8, 0, 0}, {8, 0, 4}, {2.5, 0, 4}}},
                          {"a bent front", {{0, 0, 0}, {8, 0, -1}, {48, 0, 0}, {48, 0, 24}, {0, 0, 24}}},
                          {"a long flat slant", {{0, 0, 0}, {90, 0, 0}, {90, 0, 8}, {0, 0, 20}}},
                          {"a corner a hand short of a line", {{0, 0, 0}, {12, 0, 0}, {12, 0, 3.9}, {8, 0, 8.2}, {0, 0, 8.2}}},
                          {"a tile long off the line", {{0, 0, 0}, {12, 0, 0}, {12, 0, 0.2}, {10, 0, 4.2}, {0, 0, 4.2}}}};
    for (const Case& c : cases) {
        double area = 0.0;
        for (usize i = 0; i < c.points.size(); ++i) {
            const DVec3 &a = c.points[i], &b = c.points[(i + 1) % c.points.size()];
            area += 0.5 * (a.x * b.z - b.x * a.z);
        }
        const BuildingPlan p = plan_building(set, c.points, 2, true, RoofKind::none, 35.0f, 20000, 0.0, 0, false, true, true, 0.15, 0.4);
        double ground = 0.0;
        usize stairs = 0, tiles = 0;
        float longest = 0.0f;
        for (const PiecePlace& t : p.places) {
            stairs += t.role == BuildingRole::stairs ? usize{1} : usize{0};
            if (t.role != BuildingRole::floor || t.at.y > 1.0) continue;
            ++tiles;
            longest = t.sawn ? longest : std::max({longest, t.stretch, t.stretch_z});
            ground += 16.0 * static_cast<double>(t.stretch) * static_cast<double>(t.stretch_z) * (t.sawn ? 0.5 : 1.0);
        }
        std::printf("  %s: %zu tiles, %.2f of %.2f m2, longest %.3f, %zu stairs\n", c.what, tiles, ground, std::abs(area), static_cast<double>(longest), stairs);
        GIANT_CHECK(p.problem.empty() && stairs >= 1);
        GIANT_CHECK_NEAR(ground, std::abs(area), 0.1);
        GIANT_CHECK(longest < 1.13f);
    }
}

GIANT_TEST("building flat roofs: with an edge the walls' tops are covered to their faces at skewed, sharp and slotted outlines, and random ones") {
    world::BuildingSet set;
    set.name = "plain";
    set.width = 4.0f;
    set.height = 3.0f;
    set.thickness = 0.2f;
    set.pieces = {{BuildingRole::wall, "", "wall", 1.0f}, {BuildingRole::roof, "", "roof", 1.0f}, {BuildingRole::roof_edge, "", "board", 1.0f}};
    world::BuildingSet with_hip = set;
    with_hip.pieces.push_back({BuildingRole::roof_hip, "", "hip", 1.0f});
    RoofEdgePiece board;
    board.lo = {0.0, -0.15, 0.0};
    board.hi = {4.0, 0.0, 0.12};
    const std::array<RoofEdgePiece, 1> edges{board};
    // How many of the points along the sides, a centimetre within the walls' faces and as far within the outline, lie on no tile.
    const auto bare = [&](const world::BuildingSet& of, const std::vector<DVec3>& points, bool whole_allowed) {
        const BuildingPlan p = plan_building(of, points, 1, false, RoofKind::flat, 35.0f, 20000, 0.0, 0, false, false, false, 0.15, 0.4, edges, edges);
        GIANT_CHECK(p.problem.empty());
        struct Tile {
            DVec3 at, x, z;
            bool half;
        };
        std::vector<Tile> tiles;
        for (const PiecePlace& t : p.places) {
            if (t.role != BuildingRole::roof && t.role != BuildingRole::roof_hip) continue;
            const double a = static_cast<double>(t.yaw) * 3.14159265358979323846 / 180.0;
            tiles.push_back({t.at, DVec3{std::cos(a), 0, -std::sin(a)} * (4.0 * static_cast<double>(t.stretch)), DVec3{std::sin(a), 0, std::cos(a)} * (4.0 * static_cast<double>(t.stretch_z)),
                             t.role == BuildingRole::roof_hip});
        }
        if (whole_allowed && std::none_of(tiles.begin(), tiles.end(), [](const Tile& t) { return t.half; })) return usize{0};
        const auto covered = [&](const DVec3& q) {
            return std::any_of(tiles.begin(), tiles.end(), [&](const Tile& t) {
                const DVec3 d = q - t.at;
                const double u = (d.x * t.x.x + d.z * t.x.z) / (t.x.x * t.x.x + t.x.z * t.x.z), v = (d.x * t.z.x + d.z * t.z.z) / (t.z.x * t.z.x + t.z.z * t.z.z);
                return u > -2e-3 && v > -2e-3 && (t.half ? u + v < 1.004 : u < 1.002 && v < 1.002);
            });
        };
        double area = 0.0;
        for (usize i = 0, j = points.size() - 1; i < points.size(); j = i++) area += points[j].x * points[i].z - points[i].x * points[j].z;
        usize none = 0;
        for (usize i = 0; i < points.size(); ++i) {
            const DVec3 a = points[i], b = points[(i + 1) % points.size()];
            const double n = std::hypot(b.x - a.x, b.z - a.z);
            const DVec3 e = (b - a) * (1.0 / n), out = DVec3{e.z, 0, -e.x} * (area > 0.0 ? 1.0 : -1.0);
            for (double s = 0.3; s < n - 0.3; s += 0.07) {
                for (const double by : {0.085, 0.0, -0.085}) none += covered(a + e * s + out * by) ? usize{0} : usize{1};
            }
        }
        return none;
    };
    // (Nine millimetres out of square, as points rounded to centimetres: cut all the same, without a triangle to cut with.)
    const std::vector<DVec3> skewed = {{0, 0, 0}, {9.7, 0, 0.009}, {9.69, 0, 7.3}, {-0.01, 0, 7.29}};
    GIANT_CHECK(bare(set, skewed, false) == usize{0});
    for (const PiecePlace& t : plan_building(set, skewed, 1, false, RoofKind::flat, 35.0f, 20000, 0.0, 0, false, false, false, 0.15, 0.4, edges, edges).places) {
        if (t.role == BuildingRole::roof) GIANT_CHECK(t.at.x + 4.0 * static_cast<double>(t.stretch) < 9.82 && t.at.z + 4.0 * static_cast<double>(t.stretch_z) < 7.42);
    }
    // (A triangle lying across the tiles' own run is the far kind, its picture turned to lie as theirs, either way round.)
    usize across = 0, along = 0;
    for (const PiecePlace& t : plan_building(with_hip, std::vector<DVec3>{{0, 0, 0}, {24, 0, 0}, {20, 0, 9}, {5, 0, 9}}, 1, false, RoofKind::flat, 35.0f, 20000, 0.0, 0, false, false, false, 0.15, 0.4, edges, edges).places) {
        if (t.role != BuildingRole::roof_hip) continue;
        const bool is_across = std::abs(std::sin(static_cast<double>(t.yaw) * 3.14159265358979323846 / 180.0)) > 0.7;
        GIANT_CHECK(t.far_end == is_across);
        ++(is_across ? across : along);
    }
    GIANT_CHECK(across > usize{0} && along > usize{0});
    // A corner of 14 degrees, a notch as sharp, a courtyard reached by a slot of 15 cm.
    GIANT_CHECK(bare(with_hip, {{0, 0, 0}, {24, 0, 0}, {24, 0, 6}}, false) == usize{0});
    GIANT_CHECK(bare(with_hip, {{0, 0, 0}, {20, 0, 0}, {20, 0, 12}, {11, 0, 12}, {10, 0, 4}, {9, 0, 12}, {0, 0, 12}}, false) == usize{0});
    GIANT_CHECK(bare(with_hip, {{0, 0, 0}, {20, 0, 0}, {20, 0, 16}, {10.15, 0, 16}, {10.15, 0, 11}, {15, 0, 11}, {15, 0, 5}, {5, 0, 5}, {5, 0, 11}, {10, 0, 11}, {10, 0, 16}, {0, 0, 16}}, false) == usize{0});
    u32 seed = 11;
    const auto random = [&] { return static_cast<double>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0; };
    usize worst = 0;
    for (int k = 0; k < 60; ++k) {
        const usize n = 3 + static_cast<usize>(random() * 9.0);
        std::vector<DVec3> points;
        for (usize i = 0; i < n; ++i) {
            const double a = (static_cast<double>(i) + 0.8 * random()) / static_cast<double>(n) * 6.283185307179586, r = 5.0 + 15.0 * random();
            points.push_back({r * std::cos(a), 0.0, r * std::sin(a)});
        }
        const usize none = bare(with_hip, points, true);
        if (none > 0) std::printf("  outline %d of %zu corners: %zu points bare\n", k, n, none);
        worst = std::max(worst, none);
    }
    GIANT_CHECK(worst == usize{0});
}

GIANT_TEST("building flat roofs stress: 200 random outlines are covered by about as many pieces as their area asks for, each within the limit") {
    world::BuildingSet set;
    set.name = "plain";
    set.width = 4.0f;
    set.height = 3.0f;
    set.thickness = 0.2f;
    set.pieces = {{BuildingRole::wall, "", "wall", 1.0f}, {BuildingRole::floor, "", "floor", 1.0f}, {BuildingRole::roof, "", "roof", 1.0f}, {BuildingRole::roof_hip, "", "hip", 1.0f}};
    u32 seed = 7;
    const auto random = [&] { return static_cast<double>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0; };
    usize most = 0, ragged = 0;
    for (int k = 0; k < 200; ++k) {
        // A star round its middle: notches, slivers, near-level sides.
        const usize n = 3 + static_cast<usize>(random() * (k % 20 == 0 ? 200.0 : 12.0));
        std::vector<DVec3> points;
        for (usize i = 0; i < n; ++i) {
            const double a = (static_cast<double>(i) + 0.8 * random()) / static_cast<double>(n) * 6.283185307179586, r = 3.0 + 20.0 * random();
            points.push_back({r * std::cos(a), 0.0, r * std::sin(a)});
        }
        double area = 0.0, tiled = 0.0;
        for (usize i = 0, j = n - 1; i < n; j = i++) area += (points[j].x * points[i].z - points[i].x * points[j].z) * 0.5;
        const BuildingPlan p = plan_building(set, points, 1, false, RoofKind::flat, 35.0f, 20000, 0.0, 0, false, false, false, 0.15, 0.4);
        GIANT_CHECK(p.problem.empty());
        usize tiles = 0;
        for (const PiecePlace& t : p.places) {
            if (t.role != BuildingRole::roof && t.role != BuildingRole::roof_hip) continue;
            ++tiles;
            GIANT_CHECK(std::isfinite(t.at.x) && std::isfinite(t.at.z) && t.stretch > 0.0f && t.stretch < 6.0f && t.stretch_z > 0.0f && t.stretch_z < 6.0f);
            tiled += 16.0 * static_cast<double>(t.stretch) * static_cast<double>(t.stretch_z) * (t.role == BuildingRole::roof_hip ? 0.5 : 1.0);
        }
        // (A very ragged one has whole tiles; most have not.)
        const bool whole = tiles != 0 && std::all_of(p.places.begin(), p.places.end(), [](const PiecePlace& t) { return t.role != BuildingRole::roof_hip; });
        ragged += whole;
        if (!whole && std::abs(tiled - std::abs(area)) > 0.02 * static_cast<double>(n) + 0.3) std::printf("  %zu corners: %.3f m2 tiled of %.3f\n", n, tiled, std::abs(area));
        GIANT_CHECK(whole || std::abs(tiled - std::abs(area)) < 0.02 * static_cast<double>(n) + 0.3);
        // (Rows part at every corner: a tile's worth for each module of area and some for each corner's row.)
        GIANT_CHECK(tiles <= usize{64} + 12 * n + static_cast<usize>(std::abs(area) / 8.0));
        most = std::max(most, tiles);
    }
    std::printf("  the most tiles on one: %zu, %zu with whole tiles\n", most, ragged);
    GIANT_CHECK(ragged <= usize{12});
    const std::vector<DVec3> house = {{0, 0, 0}, {11, 0, 0}, {15, 0, 5}, {15, 0, 12}, {0, 0, 9}};
    const usize full = plan_building(set, house, 1, false, RoofKind::flat, 35.0f, 20000, 0.0, 0, false, false, false, 0.15, 0.4).places.size();
    // (A row asks for room for the most its slants may take, up to four: a little over `full` they all fit.)
    for (usize limit = 1; limit <= full + 4; ++limit) {
        const BuildingPlan p = plan_building(set, house, 1, false, RoofKind::flat, 35.0f, limit, 0.0, 0, false, false, false, 0.15, 0.4);
        GIANT_CHECK(p.problem.empty() ? p.places.size() <= limit && (limit < full + 4 || p.places.size() == full) : limit < full); // (whole tiles where only those fit)
    }
}

GIANT_TEST("building roofs stand: simulated, roofs reaching far past the walls hold, a small blast by a wall takes no more of them") {
    for (const char* shape : {"gable", "hip"}) {
        usize lost[3] = {};
        usize n = 0;
        // (At 0.4 m: its lowest row of slabs lies wholly outside the walls, held by the row over it.)
        for (const auto& [past, b] : {std::pair{0.0, 8.0}, std::pair{0.4, 6.2}, std::pair{2.0, 8.0}}) {
            BreakFixture f;
            GIANT_CHECK(f.run("make_grey_box_set").ok);
            const ai::CommandResult r = f.run("build_building", {{"set", "grey box"}, {"points", {at(0, 0, 0), at(13.3, 0, 0), at(13.3, 0, b), at(0, 0, b)}},
                                                                 {"roof", shape}, {"overhang", past}});
            GIANT_CHECK(r.ok);
            if (!r.ok) return;
            GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
            f.frames(240);
            usize fell = 0;
            for (const Json& id : r.value["ids"]) fell += f.down(id.get<world::EntityId>());
            GIANT_CHECK(fell == usize{0});
            // (A wall hit: what is left is weighed anew, the roof's edges too.)
            GIANT_CHECK(f.run("explode", {{"position", {6.0, 1.0, -0.6}}, {"kilograms", 1}}).ok);
            f.frames(360);
            for (const Json& id : r.value["ids"]) {
                const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
                if (e.transform.position.y > 2.5) lost[n] += f.down(e.id);
            }
            ++n;
        }
        std::printf("  %s: roof pieces loose after 1 kg by a wall: %zu with no overhang, %zu at 0.4 m, %zu at 2 m\n", shape, lost[0], lost[1], lost[2]);
        GIANT_CHECK(lost[1] <= lost[0] + 8 && lost[2] <= lost[0] + 16);
    }
}

GIANT_TEST("building stairs stress: every storey is stepped onto from a flight's top, in houses of many sizes and turns") {
    Fixture f;
    GIANT_CHECK(f.run("make_grey_box_set").ok);
    usize houses = 0, stranded = 0;
    for (int a = 2; a <= 6; ++a) {
        for (int b = 1; b <= 5; ++b) {
            for (int storeys = 2; storeys <= 5; ++storeys) {
                for (int wind = 0; wind < 2; ++wind) {
                    const double x0 = static_cast<double>(houses) * 30.0;
                    Json rect = {at(x0, 0, 0), at(x0 + 4 * a, 0, 0), at(x0 + 4 * a, 0, 4 * b), at(x0, 0, 4 * b)};
                    if (wind == 1) rect = {rect[0], rect[3], rect[2], rect[1]};
                    const ai::CommandResult r =
                        f.run("build_building", {{"set", "grey box"}, {"points", rect}, {"storeys", storeys}, {"roof", "none"}});
                    GIANT_CHECK(r.ok);
                    ++houses;
                    // Floors by storey, and each flight's top tread: the floor a module past it must be there.
                    std::vector<std::vector<WorldBox>> floors(static_cast<usize>(storeys));
                    std::vector<const world::Entity*> flights;
                    KitBoxes boxes;
                    for (const Json& id : r.value["ids"]) {
                        const world::Entity& e = *f.state.scene.find(id.get<world::EntityId>());
                        if (e.name == "floor") {
                            floors[static_cast<usize>(std::lround(e.transform.position.y / 3.0))].push_back(*entity_box(f.state.scene, &f.meshes, e, &boxes));
                        }
                        if (e.name == "stairs") flights.push_back(&e);
                    }
                    // (With landings a flight needs floor on one side only: any house of two tiles has it.)
                    GIANT_CHECK(flights.size() == static_cast<usize>(storeys - 1));
                    for (const world::Entity* fl : flights) {
                        const auto k = static_cast<usize>(std::lround(fl->transform.position.y / 3.0));
                        // Its top end: back at the side it began, on its far half (3 m along its z), at the next
                        // storey; a floor there to step onto. Its foot: on the near half, a floor to step from.
                        const Quat q = fl->transform.rotation;
                        const Vec3 ax = rotate(q, Vec3{1.0f, 0.0f, 0.0f});
                        const Vec3 az = rotate(q, Vec3{0.0f, 0.0f, 1.0f});
                        const auto floor_at = [&](usize storey, const DVec3& p) {
                            return std::any_of(floors[storey].begin(), floors[storey].end(), [&](const WorldBox& t) {
                                return p.x > t.lo.x && p.x < t.hi.x && p.z > t.lo.z && p.z < t.hi.z;
                            });
                        };
                        const bool onto = floor_at(k + 1, fl->transform.position - DVec3{ax.x, 0.0, ax.z} * 0.3 + DVec3{az.x, 0.0, az.z} * 3.0);
                        const bool from = floor_at(k, fl->transform.position - DVec3{ax.x, 0.0, ax.z} * 0.3 + DVec3{az.x, 0.0, az.z} * 1.0);
                        if (!onto || !from) ++stranded;
                        GIANT_CHECK(onto && from);
                    }
                }
            }
        }
    }
    std::printf("    %zu houses, %zu with the top storey stranded\n", houses, stranded);
    GIANT_CHECK(stranded == usize{0});
}

GIANT_TEST("building street stress: 20,000 pieces of whole houses build, draw as shared instances, and undo quickly") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    const std::unique_ptr<render::Renderer> renderer = render::Renderer::create(*device);
    ai::CommandRegistry commands;
    MeshLibrary meshes(renderer.get());
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    register_building_commands(commands, state);
    const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };
    GIANT_CHECK(run("make_grey_box_set", Json::object()).ok);
    // Houses of 2 to 4 storeys and a few sizes, gabled on a street, until 20,000 pieces.
    usize pieces = 0, houses = 0;
    double slowest = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    while (pieces < 20000) {
        const double x = static_cast<double>(houses % 20) * 20.0;
        const double z = static_cast<double>(houses / 20) * 18.0;
        const double a = 8.0 + 4.0 * static_cast<double>(houses % 3);
        const double b = 8.0 + 4.0 * static_cast<double>(houses % 2);
        const auto h0 = std::chrono::steady_clock::now();
        const ai::CommandResult r = run("build_building", {{"set", "grey box"},
                                                          {"points", {at(x, 0, z), at(x + a, 0, z), at(x + a, 0, z + b), at(x, 0, z + b)}},
                                                          {"storeys", 2 + houses % 3},
                                                          {"pitch", 30 + 5 * static_cast<int>(houses % 4)}});
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - h0).count());
        GIANT_CHECK(r.ok);
        if (!r.ok) break;
        pieces += r.value["ids"].size();
        ++houses;
    }
    const double build = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    usize kit_pieces = 0;
    for (const world::Kit& k : state.scene.kits) kit_pieces += k.pieces.size();
    SceneFrame frame;
    const auto f0 = std::chrono::steady_clock::now();
    scene_frame(state.scene, *renderer, meshes, frame);
    const double first = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - f0).count();
    const auto f1 = std::chrono::steady_clock::now();
    scene_frame(state.scene, *renderer, meshes, frame);
    const double steady = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - f1).count();
    usize drawn = 0;
    for (const render::Instance& i : frame.instances) drawn += i.mesh != render::k_no_mesh;
    const usize kits = state.scene.kits.size();
    const auto u0 = std::chrono::steady_clock::now();
    while (commands.undo()) {
    }
    const double undo = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - u0).count();
    std::printf("    %zu houses, %zu pieces in %.0f ms (slowest house %.0f ms); %zu kits (%zu kit pieces); %zu instances, %zu "
                "materials; first frame %.0f ms, next %.1f ms; all undone in %.0f ms\n",
                houses, pieces, build, slowest, kits, kit_pieces, drawn, frame.materials.size(), first, steady,
                undo);
    // (Debug with ASan: a release build is several times quicker.)
    GIANT_CHECK(slowest < 2000.0);
    GIANT_CHECK(drawn >= pieces && drawn <= pieces * 4);
    GIANT_CHECK(frame.materials.size() <= usize{8});
    GIANT_CHECK(kits < usize{200}); // cut roof rows and gables in sixteenths: few, shared
    GIANT_CHECK(state.scene.entities().empty());
}

GIANT_TEST("building editor places: a grey-box house from the Add menu in one undo step, the tool's options for new buildings") {
    Fixture f;
    register_viewport_commands(f.commands, f.state);
    // No set yet: the grey-box set is made, then the house; both go with one undo.
    const usize steps = f.commands.undo_history().size();
    const ai::CommandResult r = f.run("add_grey_box_building", {{"position", {10.0, 0.0, 10.0}}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value.contains("id") && r.value["storeys"] == 2 && r.value["roof"] == "gable");
    GIANT_CHECK(f.state.scene.building_sets.size() == usize{1});
    usize doors = 0, windows = 0, flights = 0;
    for (const world::Entity& e : f.state.scene.entities()) {
        doors += e.name == "door";
        windows += e.name == "window";
        flights += e.name == "stairs";
    }
    GIANT_CHECK(doors == usize{1} && windows > usize{0} && flights == usize{1});
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.entities().empty() && f.state.scene.building_sets.empty() && f.state.scene.kits.empty());
    // Again with the set there: only a house.
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.run("add_grey_box_building", {{"position", {40.0, 0.0, 10.0}}}).ok);
    GIANT_CHECK(f.state.scene.building_sets.size() == usize{1});
    // The Build tool's options for new buildings, kept and refused as they should be.
    const ai::CommandResult t = f.run("set_viewport_tool", {{"build_roof_shape", "flat"}, {"build_windows", 3}, {"build_door", false}, {"build_stairs", false}});
    GIANT_CHECK(t.ok);
    GIANT_CHECK(f.state.tool.build_roof_shape == "flat" && f.state.tool.build_windows == 3u && !f.state.tool.build_door && !f.state.tool.build_stairs);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"build_roof_shape", "dome"}}).ok);
    GIANT_CHECK(f.run("set_viewport_tool", {{"build_roof_shape", "hip"}}).ok && f.state.tool.build_roof_shape == "hip");
    GIANT_CHECK(f.run("set_viewport_tool", {{"build_roof_shape", "flat"}}).ok);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"build_windows", 17}}).ok);
    // A piece read back to its set, role and variant (the Building piece card's view of it).
    const world::Entity& any = f.state.scene.entities().front();
    const std::optional<PlacedPiece> of = building_piece_of(f.state.scene, any);
    GIANT_CHECK(of.has_value() && of->set->name == "grey box");
    GIANT_CHECK(is_grey_box_set(*of->set));
    // set_viewport_tool's answer carries the new options.
    for (const char* key : {"build_roof_shape", "build_windows", "build_door", "build_stairs"}) GIANT_CHECK(t.value.contains(key));
}

GIANT_TEST("building editor places: the house stands on the ground, a removed grey box is made again, folder sets keep apart") {
    Fixture f;
    // Asked for at eye height (the Add menu's point ahead): the house's lowest piece sits on the ground.
    GIANT_CHECK(f.run("add_grey_box_building", {{"position", {0.0, 7.5, -16.0}}}).ok);
    double lowest = 1e300;
    for (const world::Entity& e : f.state.scene.entities()) lowest = std::min(lowest, e.transform.position.y);
    GIANT_CHECK(std::abs(lowest) < 1e-6);
    // The grey box's module changed by making it again keeps its weights and breakable.
    std::vector<world::BuildingPiece> pieces = f.state.scene.building_sets[0].pieces;
    pieces[0].weight = 3.0f;
    Json list = Json::array();
    for (const world::BuildingPiece& p : pieces) list.push_back({{"role", world::to_string(p.role)}, {"kit", p.kit}, {"weight", p.weight}});
    GIANT_CHECK(f.run("set_building_set", {{"name", "grey box"}, {"pieces", list}, {"breakable", false}}).ok);
    GIANT_CHECK(!f.run("set_building_set", {{"name", "grey box"}, {"width", 3.0}}).ok);
    GIANT_CHECK(f.run("make_grey_box_set", {{"replace", true}, {"width", 3.0}}).ok);
    GIANT_CHECK(f.state.scene.building_sets[0].width == 3.0f && f.state.scene.building_sets[0].pieces[0].weight == 3.0f &&
                !f.state.scene.building_sets[0].breakable);
    // Removed (its kits left for what was built), it can be made again, and so can the Add menu's house.
    GIANT_CHECK(f.run("remove_building_set", {{"name", "grey box"}}).ok);
    GIANT_CHECK(f.run("make_grey_box_set", Json::object()).ok);
    GIANT_CHECK(f.run("remove_building_set", {{"name", "grey box"}}).ok);
    GIANT_CHECK(f.run("add_grey_box_building", {{"position", {60.0, 0.0, 0.0}}}).ok);
    // Folders' sets: a folder's own set again, another folder of the same name a new name.
    world::BuildingSet from_a;
    from_a.name = "walls";
    from_a.pieces.push_back({world::BuildingRole::wall, "assets/a/walls/Wall.glb", std::string(), 1.0f});
    std::vector<world::BuildingSet> sets{from_a};
    bool replace = false;
    GIANT_CHECK(building_set_name_for(sets, "assets/a/walls/", &replace) == "walls" && replace);
    GIANT_CHECK(building_set_name_for(sets, "assets/b/walls", &replace) == "walls 2" && !replace);
    GIANT_CHECK(building_set_name_for(sets, "assets/c/doors", &replace) == "doors" && !replace);
    world::BuildingSet grey;
    grey.name = "grey box";
    sets.push_back(grey);
    GIANT_CHECK(building_set_name_for(sets, "art/grey box", &replace) == "grey box 2" && !replace);
}

namespace {
// The pictured kit in `folder`: walls, windows, a door, a floor and a roof, `each` files of a role.
void write_house_kit(const fs::path& folder, int each) {
    for (int i = 0; i < each; ++i) {
        const std::string n = std::to_string(i) + ".glb";
        write_mapped(folder / ("Wall_" + n), {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
        write_mapped(folder / ("Wall_Window_" + n), {0, 0, -0.1f}, {4, 3, 0.1f}, false, 2.0f, 1.5f);
        write_mapped(folder / ("Floor_" + n), {0, -0.2f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
        write_mapped(folder / ("Roof_" + n), {0, 0, 0}, {4, 0.15f, 4}, true, 2.0f, 2.0f);
    }
    write_box(folder / "Wall_Door.glb", {0, 0, -0.1f}, {4, 3, 0.1f});
    write_box(folder / "Roof_Edge_Gutter.glb", {0, -0.1f, 0}, {4, 0.1f, 0.15f});
}
// Frames as the editor runs them until nothing waits; how many.
int frames_until_built(Fixture& f, int most = 60000) {
    int n = 0;
    for (; n < most; ++n) {
        f.meshes.poll();
        building_frame(f.commands, f.state);
        if ((f.state.building_loads == nullptr || f.state.building_loads->asks.empty()) && f.meshes.loading().empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return n;
}
Json house_at(double x, double w, double d, const char* roof) {
    return {{"set", "kit"}, {"points", {{x, 0, 0}, {x + w, 0, 0}, {x + w, 0, d}, {x, 0, d}}}, {"storeys", 2}, {"roof", roof}};
}
} // namespace

GIANT_TEST("building sets in the background: the same set, houses and swaps as at once, in the order asked, one undo step each") {
    Fixture now, later;
    write_house_kit(now.folder, 2);
    const Json make = {{"name", "kit"}, {"folder", path_to_utf8(now.folder)}};
    // (Lengths no module fits, so pieces are cut to fit, gables and hips made.)
    const std::vector<Json> houses = {house_at(0, 12.7, 9.3, "gable"), house_at(40, 11.1, 8.2, "hip"), house_at(80, 8, 8, "flat")};
    GIANT_CHECK(now.run("make_building_set", make).ok);
    for (const Json& h : houses) GIANT_CHECK(now.run("build_building", h).ok);

    std::vector<std::string> told;
    const std::string empty = world::save_scene(later.state.scene);
    const auto ask = [&](const char* command, const Json& args, const std::string& name) {
        return build_when_ready(later.commands, later.state, command, args, [&told, name](const ai::CommandResult& r) { told.push_back(name + (r.ok ? "" : ": " + r.error)); });
    };
    const ai::CommandResult first = ask("make_building_set", make, "set");
    GIANT_CHECK(first.ok && first.value["loading"] == true && !first.value["meshes"].empty() && world::save_scene(later.state.scene) == empty);
    for (usize i = 0; i < houses.size(); ++i) GIANT_CHECK(ask("build_building", houses[i], "house " + std::to_string(i)).value["loading"] == true);
    GIANT_CHECK(told.empty() && later.state.scene.building_sets.empty() && later.meshes.meshes().empty());
    GIANT_CHECK(frames_until_built(later) > 0);
    GIANT_CHECK(told == std::vector<std::string>({"set", "house 0", "house 1", "house 2"}));
    GIANT_CHECK(world::save_scene(later.state.scene) == world::save_scene(now.state.scene));
    int undone = 0;
    while (later.commands.undo()) ++undone;
    GIANT_CHECK(undone == 4 && later.state.scene.entities().empty() && later.state.scene.building_sets.empty() && later.state.scene.kits.empty());
    while (later.commands.redo()) {}
    GIANT_CHECK(world::save_scene(later.state.scene) == world::save_scene(now.state.scene));
    // With all its files there the next stands at once, and so does a swap of one already read.
    GIANT_CHECK(!ask("build_building", house_at(120, 12.7, 9.3, "gable"), "again").value.contains("loading") && now.run("build_building", house_at(120, 12.7, 9.3, "gable")).ok);
    world::EntityId wall = 0;
    for (const world::Entity& e : later.state.scene.entities()) {
        if (wall == 0 && e.name.starts_with("wall")) wall = e.id;
    }
    GIANT_CHECK(wall != 0);
    const Json swap = {{"ids", {wall}}, {"role", "door"}};
    (void)ask("swap_building_pieces", swap, "swap");
    GIANT_CHECK(now.run("swap_building_pieces", swap).ok);
    (void)frames_until_built(later);
    GIANT_CHECK(told.back() == "swap" && world::save_scene(later.state.scene) == world::save_scene(now.state.scene));
    // A command asked for in the background by hand says it waits, changes nothing, and does it when asked again.
    Fixture hand;
    GIANT_CHECK(hand.run("make_building_set", make).ok);
    Fixture cold;
    cold.state.scene.building_sets = hand.state.scene.building_sets;
    cold.state.scene.kits = hand.state.scene.kits;
    Json walls = {{"set", "kit"}, {"points", {{0, 0, 0}, {13.3, 0, 0}}}, {"background", true}};
    int waits = 0;
    ai::CommandResult r = cold.run("build_walls", walls);
    for (; r.ok && r.value.value("loading", false) && waits < 60000; ++waits) {
        GIANT_CHECK(cold.state.scene.entities().empty() && !r.value["meshes"].empty());
        cold.meshes.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        r = cold.run("build_walls", walls);
    }
    walls.erase("background");
    GIANT_CHECK(waits > 0 && r.ok && hand.run("build_walls", walls).ok && world::save_scene(cold.state.scene) == world::save_scene(hand.state.scene));
}

GIANT_TEST("building sets in the background: missing and broken files say so as at once, and one made good is read") {
    Fixture now, later;
    write_house_kit(now.folder, 1);
    GIANT_CHECK(now.run("make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(now.folder)}}).ok);
    later.state.scene.building_sets = now.state.scene.building_sets;
    later.state.scene.kits = now.state.scene.kits;
    Fixture at_once; // (nothing read yet)
    at_once.state.scene.building_sets = now.state.scene.building_sets;
    at_once.state.scene.kits = now.state.scene.kits;
    const fs::path wall = now.folder / "Wall_0.glb", floor = now.folder / "Floor_0.glb";
    fs::rename(wall, now.folder / "away");
    std::ofstream(floor, std::ios::binary | std::ios::trunc) << "glTF and then nothing that is one";
    std::vector<ai::CommandResult> told;
    const auto build = [&] {
        (void)build_when_ready(later.commands, later.state, "build_building", house_at(0, 12, 8, "gable"), [&](const ai::CommandResult& r) { told.push_back(r); });
        return frames_until_built(later);
    };
    GIANT_CHECK(build() < 60000 && told.size() == 1);
    const ai::CommandResult said = at_once.run("build_building", house_at(0, 12, 8, "gable"));
    GIANT_CHECK(told.back().ok == said.ok && told.back().error == said.error && told.back().value == said.value);
    GIANT_CHECK(world::save_scene(later.state.scene) == world::save_scene(at_once.state.scene));
    // Asked again with the files as they were: refused the same, no loop.
    GIANT_CHECK(build() < 60000 && told.size() == 2);
    // Made good: read at once when next asked for.
    fs::rename(now.folder / "away", wall);
    write_mapped(floor, {0, -0.2f, 0}, {4, 0, 4}, true, 2.0f, 2.0f);
    const usize before = later.state.scene.entities().size();
    GIANT_CHECK(build() < 60000 && told.size() == 3 && told.back().ok && later.state.scene.entities().size() > before);
    // A file that went away between being read and being cut: placed whole, with the warning.
    Fixture gone;
    gone.state.scene.building_sets = now.state.scene.building_sets;
    GIANT_CHECK(gone.meshes.load(path_to_utf8(wall)).mesh != nullptr);
    fs::remove(wall);
    MeshLibrary::forget_cuts();
    (void)build_when_ready(gone.commands, gone.state, "build_walls", {{"set", "kit"}, {"points", {{0, 0, 0}, {4, 0, 0}}}});
    GIANT_CHECK(frames_until_built(gone) < 60000 && !gone.state.scene.entities().empty());
}

GIANT_TEST("building sets in the background: the set changed or removed, the scene replaced and everything let go while it loads") {
    Fixture source;
    write_house_kit(source.folder, 2);
    GIANT_CHECK(source.run("make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(source.folder)}}).ok);
    const auto start = [&](Fixture& f, std::vector<ai::CommandResult>& told, int frames) {
        f.state.scene.building_sets = source.state.scene.building_sets;
        f.state.scene.kits = source.state.scene.kits;
        for (int i = 0; i < 2; ++i) {
            const ai::CommandResult r = build_when_ready(f.commands, f.state, "build_building", house_at(40.0 * i, 12.7, 9.3, "gable"), [&told](const ai::CommandResult& t) { told.push_back(t); });
            GIANT_CHECK(r.ok && r.value.value("loading", false));
        }
        for (int i = 0; i < frames; ++i) {
            f.meshes.poll();
            building_frame(f.commands, f.state);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    for (const int frames : {0, 1, 5, 20, 60}) {
        {
            // Changed (another module): what stands is as if asked of the set as it is then.
            Fixture f;
            std::vector<ai::CommandResult> told;
            start(f, told, frames);
            const bool none_yet = told.empty();
            GIANT_CHECK(f.run("set_building_set", {{"name", "kit"}, {"width", 2.0}}).ok);
            GIANT_CHECK(frames_until_built(f) < 60000 && told.size() == 2 && told[0].ok && told[1].ok);
            if (none_yet) {
                Fixture same;
                same.state.scene.building_sets = source.state.scene.building_sets;
                same.state.scene.kits = source.state.scene.kits;
                GIANT_CHECK(same.run("set_building_set", {{"name", "kit"}, {"width", 2.0}}).ok);
                for (int i = 0; i < 2; ++i) GIANT_CHECK(same.run("build_building", house_at(40.0 * i, 12.7, 9.3, "gable")).ok);
                GIANT_CHECK(world::save_scene(same.state.scene) == world::save_scene(f.state.scene));
            }
        }
        {
            Fixture f;
            std::vector<ai::CommandResult> told;
            start(f, told, frames);
            const usize built = told.size();
            GIANT_CHECK(f.run("remove_building_set", {{"name", "kit"}}).ok);
            GIANT_CHECK(frames_until_built(f) < 60000 && told.size() == 2);
            for (usize i = built; i < 2; ++i) GIANT_CHECK(!told[i].ok && told[i].error.find("kit") != std::string::npos);
        }
        {
            Fixture f;
            std::vector<ai::CommandResult> told;
            start(f, told, frames);
            const usize built = told.size();
            f.state.scene = world::Scene{};
            ++f.state.scene_generation;
            GIANT_CHECK(frames_until_built(f) < 60000 && told.size() == 2 && f.state.scene.entities().empty());
            for (usize i = built; i < 2; ++i) GIANT_CHECK(!told[i].ok);
        }
        {
            // The editor closed: nothing is told, nothing is touched after.
            std::vector<ai::CommandResult> told;
            Fixture f;
            start(f, told, frames);
        }
    }
}

GIANT_TEST("building sets in the background: a big set is ready soon after the Build tool is taken, and no frame waits for a file") {
    Fixture source;
    write_house_kit(source.folder, 60); // 242 files
    Fixture f;
    double longest_poll = 0, longest_build = 0;
    int frames = 0, anew = 0;
    u64 version = 0;
    const auto run_frames = [&](const auto& done) {
        for (; frames < 120000 && !done(); ++frames) {
            const auto a = std::chrono::steady_clock::now();
            f.meshes.poll();
            const auto b = std::chrono::steady_clock::now();
            building_frame(f.commands, f.state);
            const auto c = std::chrono::steady_clock::now();
            if (std::exchange(version, f.meshes.version()) != f.meshes.version()) ++anew;
            longest_poll = std::max(longest_poll, std::chrono::duration<double, std::milli>(b - a).count());
            longest_build = std::max(longest_build, std::chrono::duration<double, std::milli>(c - b).count());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto start = std::chrono::steady_clock::now();
    const auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); };
    bool made = false;
    (void)build_when_ready(f.commands, f.state, "make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(source.folder)}}, [&](const ai::CommandResult& r) { made = r.ok; });
    run_frames([&] { return f.state.building_loads->asks.empty(); });
    GIANT_CHECK(made && f.state.scene.building_sets.size() == 1 && f.state.scene.building_sets[0].pieces.size() >= 242);
    std::printf("  made after %.0f ms, %d frames; the longest poll %.2f ms, building frame %.2f ms\n", ms(), frames, longest_poll, longest_build);
    f.state.tool.kind = ViewportTool::Kind::build;
    f.state.tool.build_set = "kit";
    anew = 0;
    usize most = 0;
    run_frames([&] {
        most = std::max(most, f.meshes.loading().size());
        return f.state.building_loads->warm_next > 0 && f.state.building_loads->warm_next == f.state.building_loads->warm_files.size() && f.meshes.loading().empty();
    });
    GIANT_CHECK(most > 50 && f.meshes.loading().empty());
    std::printf("  ready after %.0f ms, %d frames; the longest poll %.2f ms, building frame %.2f ms; the scene made anew %d times\n", ms(), frames, longest_poll,
                longest_build, anew);
    GIANT_CHECK(f.meshes.read_here() == 0);
    // Every file, and as many cuts as are made ahead (12 pieces and more each).
    GIANT_CHECK(f.meshes.meshes().size() > 242 + 64 * 5 && f.meshes.meshes().size() < 242 + 64 * 40);
    // Nine houses asked for at once, most cut to fit, in the end as they are at once.
    (void)build_when_ready(f.commands, f.state, "build_building", house_at(0, 16, 8, "flat"));
    for (int i = 1; i <= 8; ++i) (void)build_when_ready(f.commands, f.state, "build_building", house_at(40.0 * i, 9.0 + 0.37 * i, 8.1, i % 2 == 0 ? "hip" : "gable"));
    run_frames([&] { return f.state.building_loads->asks.empty(); });
    GIANT_CHECK(f.meshes.read_here() == 0); // (no file was read by a frame)
    std::printf("  9 houses after %.0f ms, %d frames; the longest poll %.2f ms, building frame %.2f ms\n", ms(), frames, longest_poll, longest_build);
    Fixture now;
    GIANT_CHECK(now.run("make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(source.folder)}}).ok && now.run("build_building", house_at(0, 16, 8, "flat")).ok);
    for (int i = 1; i <= 8; ++i) GIANT_CHECK(now.run("build_building", house_at(40.0 * i, 9.0 + 0.37 * i, 8.1, i % 2 == 0 ? "hip" : "gable")).ok);
    GIANT_CHECK(world::save_scene(now.state.scene) == world::save_scene(f.state.scene));
}

GIANT_TEST("building sets in the background: with a small set in the tool's hand the first house stands at once; put away, the rest is not read") {
    Fixture source;
    write_house_kit(source.folder, 6);
    GIANT_CHECK(source.run("make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(source.folder)}}).ok);
    const auto copy = [&](Fixture& f) {
        f.state.scene.building_sets = source.state.scene.building_sets;
        f.state.scene.kits = source.state.scene.kits;
        f.state.tool.build_set = "kit";
        f.state.tool.kind = ViewportTool::Kind::build;
        building_frame(f.commands, f.state);
    };
    // (Without an edge its flat roof is whole tiles, all made ahead: with one its outer tiles are cut to the walls' faces.)
    Json whole = house_at(0, 16, 8, "flat");
    whole["roof_edges"] = false;
    {
        Fixture f;
        copy(f);
        GIANT_CHECK(f.meshes.loading().size() == 26 && frames_until_built(f) > 0);
        const ai::CommandResult r = build_when_ready(f.commands, f.state, "build_building", whole);
        GIANT_CHECK(r.ok && !r.value.contains("loading") && !f.state.scene.entities().empty() && f.meshes.read_here() == 0);
        // Nothing is read or cut again with nothing changed; a changed weight finds all there.
        const usize meshes = f.meshes.meshes().size();
        const u64 version = f.meshes.version();
        for (int i = 0; i < 20; ++i) building_frame(f.commands, f.state);
        GIANT_CHECK(f.meshes.loading().empty());
        f.state.scene.building_sets[0].pieces[0].weight = 3.0f;
        (void)frames_until_built(f);
        GIANT_CHECK(f.meshes.meshes().size() == meshes && f.meshes.version() == version);
    }
    {
        // What is asked for goes before what is read ahead: a wall of one piece, the last of the queue.
        Fixture f;
        copy(f);
        const std::string last = f.meshes.loading().back().first;
        (void)f.meshes.load_later(last);
        for (int i = 0; i < 60000 && f.meshes.is_loading(last); ++i) {
            f.meshes.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        GIANT_CHECK(f.meshes.find(last) != nullptr && f.meshes.loading().size() > 5);
        // Put away: those not started are let go.
        f.state.tool.kind = ViewportTool::Kind::position;
        building_frame(f.commands, f.state);
        GIANT_CHECK(f.meshes.loading().size() <= MeshLibrary::k_poll_files);
        (void)frames_until_built(f);
        // (Cuts that wait too, all files read.)
        for (const world::BuildingPiece& p : f.state.scene.building_sets[0].pieces) {
            if (!p.mesh.empty()) GIANT_CHECK(f.meshes.load(p.mesh).mesh != nullptr);
        }
        f.state.tool.kind = ViewportTool::Kind::build;
        for (int i = 0; i < 3; ++i) building_frame(f.commands, f.state);
        GIANT_CHECK(f.meshes.loading().size() > 5);
        f.state.tool.kind = ViewportTool::Kind::position;
        building_frame(f.commands, f.state);
        GIANT_CHECK(f.meshes.loading().empty());
        // Taken again: read on.
        f.state.tool.kind = ViewportTool::Kind::build;
        building_frame(f.commands, f.state);
        (void)frames_until_built(f);
        GIANT_CHECK(!build_when_ready(f.commands, f.state, "build_building", whole).value.contains("loading"));
    }
}

GIANT_TEST("building sets in the background: a file exported again after it was loaded is cut from as it is now, once") {
    for (const bool stretched : {false, true}) {
        Fixture now, later;
        const auto wall = [&](float repeat) { write_mapped(now.folder / "Wall.glb", {0, 0, -0.1f}, {4, 3, 0.1f}, false, repeat, 1.5f); };
        wall(2.0f);
        const Json make = {{"name", "kit"}, {"folder", path_to_utf8(now.folder)}, {"fill", false}};
        const Json walls = {{"set", "kit"}, {"points", {{0, 0, 0}, {stretched ? 13.3 : 12.0, 0, 0}}}};
        GIANT_CHECK(now.run("make_building_set", make).ok && later.run("make_building_set", make).ok);
        if (stretched) GIANT_CHECK(now.run("build_walls", walls).ok && later.run("build_walls", walls).ok);
        std::this_thread::sleep_for(std::chrono::milliseconds(20)); // (another time written)
        wall(1.0f);
        if (stretched) {
            // Read again by hand while a stretch of it is on its way: that one is the new file's too.
            const std::string file = path_to_utf8(now.folder / "Wall.glb");
            const std::string other = MeshLibrary::stretched_path(MeshLibrary::normalize(file), Vec3{0.75f, 1.0f, 1.0f}).value_or("none");
            (void)later.meshes.load_later(other);
            later.meshes.poll();
            GIANT_CHECK(later.meshes.reload(file).mesh != nullptr && now.meshes.reload(file).mesh != nullptr);
            (void)frames_until_built(later);
            const MeshLibrary::Mesh* const got = later.meshes.find(other);
            const MeshLibrary::Loaded want = now.meshes.load(other);
            GIANT_CHECK(got != nullptr && want.mesh != nullptr && later.meshes.loading().empty());
            // Exported twice more and read again in the background each time: its stretch follows each time.
            for (const float repeat : {3.0f, 4.0f}) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                wall(repeat);
                const u64 was = later.meshes.find(other)->serial;
                (void)later.meshes.load_later(file, true);
                (void)frames_until_built(later);
                later.meshes.forget_loading(file);
                (void)frames_until_built(later);
                GIANT_CHECK(later.meshes.find(other)->serial != was);
            }
            // Broken, it is not read over and over: the answer is that it failed, and what was loaded stays.
            std::ofstream(now.folder / "Wall.glb", std::ios::binary | std::ios::trunc) << "no model";
            (void)later.meshes.load_later(file, true);
            (void)frames_until_built(later);
            const MeshLibrary::Loading said = later.meshes.load_later(file, true);
            GIANT_CHECK(said.done && said.loaded.mesh == nullptr && !said.loaded.error.empty() && later.meshes.find(file) != nullptr);
            continue;
        }
        const u64 read = later.meshes.read_here();
        (void)build_when_ready(later.commands, later.state, "build_walls", walls);
        u32 rounds = 0;
        for (int i = 0; i < 60000 && !later.state.building_loads->asks.empty(); ++i) {
            rounds = std::max(rounds, later.state.building_loads->asks.front().rounds);
            later.meshes.poll();
            building_frame(later.commands, later.state);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        GIANT_CHECK(rounds < 6 && later.meshes.read_here() == read);
        GIANT_CHECK(now.run("build_walls", walls).ok && !later.state.scene.entities().empty());
        GIANT_CHECK(world::save_scene(later.state.scene) == world::save_scene(now.state.scene));
        const std::string file = MeshLibrary::normalize(path_to_utf8(now.folder / "Wall.glb"));
        GIANT_CHECK(later.meshes.find(file)->stamp == now.meshes.find(file)->stamp);
    }
}

GIANT_TEST("building sets in the background: undo and Esc drop what waits, play holds it, weights of 0 and names in use are as at once") {
    Fixture source;
    write_house_kit(source.folder, 1);
    const std::string folder = path_to_utf8(source.folder);
    GIANT_CHECK(source.run("make_building_set", {{"name", "kit"}, {"folder", folder}}).ok);
    const auto copy = [&](Fixture& f) {
        f.state.scene.building_sets = source.state.scene.building_sets;
        f.state.scene.kits = source.state.scene.kits;
    };
    const auto build = [](Fixture& f, double x) { return build_when_ready(f.commands, f.state, "build_building", house_at(x, 12, 8, "gable")); };
    {
        Fixture f;
        copy(f);
        GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}}).ok);
        (void)build(f, 0);
        (void)build(f, 40);
        // The last asked goes first, then the other, then what was done before them.
        GIANT_CHECK(undo_waiting_build(f.commands, f.state) == "build_building" && f.state.building_loads->asks.size() == 1);
        GIANT_CHECK(f.state.ground_wait.run(f.state, f.commands, "undo", Json::object()).value.contains("dropped") && f.state.building_loads->asks.empty());
        GIANT_CHECK(f.state.scene.entities().size() == 1);
        GIANT_CHECK(f.state.ground_wait.run(f.state, f.commands, "undo", Json::object()).ok && f.state.scene.entities().empty());
        // Something done since is undone first; Esc drops the last.
        (void)build(f, 0);
        GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}}).ok && !undo_waiting_build(f.commands, f.state));
        GIANT_CHECK(drop_waiting_build(f.state) && !drop_waiting_build(f.state));
        // The first stands, the second still waits: it is the last thing done.
        (void)build(f, 0);
        (void)build(f, 40);
        for (int i = 0; i < 60000 && f.state.building_loads->asks.size() == 2; ++i) {
            f.meshes.poll();
            building_frame(f.commands, f.state);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const usize stands = f.state.scene.entities().size();
        GIANT_CHECK(stands > 1 && undo_waiting_build(f.commands, f.state) && f.state.scene.entities().size() == stands);
        (void)frames_until_built(f);
        GIANT_CHECK(f.state.scene.entities().size() == stands);
    }
    {
        // Weights of 0 all round: each alike, in the background too.
        Fixture f, now;
        for (Fixture* one : {&f, &now}) {
            copy(*one);
            for (world::BuildingPiece& p : one->state.scene.building_sets[0].pieces) p.weight = 0.0f;
        }
        (void)build(f, 0);
        (void)frames_until_built(f);
        GIANT_CHECK(now.run("build_building", house_at(0, 12, 8, "gable")).ok && world::save_scene(f.state.scene) == world::save_scene(now.state.scene));
        GIANT_CHECK(std::any_of(f.state.scene.entities().begin(), f.state.scene.entities().end(), [](const world::Entity& e) { return e.name.starts_with("roof_edge"); }));
    }
    {
        // Two folders of one name asked for before either is read, and the first twice.
        Fixture f;
        fs::create_directories(f.folder / "a" / "walls");
        fs::create_directories(f.folder / "b" / "walls");
        write_house_kit(f.folder / "a" / "walls", 1);
        write_house_kit(f.folder / "b" / "walls", 1);
        int ok = 0, not_ok = 0;
        for (const char* at : {"a", "b", "a"}) {
            const std::string from = path_to_utf8(f.folder / at / "walls") + "/";
            bool replace = false;
            const std::string name = building_set_name_for(f.state, from, &replace);
            GIANT_CHECK(name == (at[0] == 'a' ? "walls" : "walls 2"));
            (void)build_when_ready(f.commands, f.state, "make_building_set", {{"name", name}, {"folder", from}, {"replace", replace}},
                                   [&](const ai::CommandResult& r) { ++(r.ok ? ok : not_ok); });
        }
        (void)frames_until_built(f);
        GIANT_CHECK(ok == 3 && not_ok == 0 && f.state.scene.building_sets.size() == 2);
    }
    BreakFixture f;
    copy(f);
    (void)build(f, 0);
    const usize before = f.state.scene.entities().size();
    GIANT_CHECK(f.play.start(f.state.scene, f.state.camera, f.state.scene_generation) && f.play.playing());
    for (int i = 0; i < 50; ++i) building_frame(f.commands, f.state);
    GIANT_CHECK(f.state.building_loads->asks.size() == 1 && f.state.scene.entities().size() == before);
    f.play.stop(f.state.camera);
    (void)frames_until_built(f);
    GIANT_CHECK(f.state.scene.entities().size() > before);
}

namespace {
// A wall 4 m by 3 m of about `triangles`, a grid on each side of it.
void write_heavy_wall(const fs::path& file, u32 triangles) {
    const u32 n = static_cast<u32>(std::lround(std::sqrt(static_cast<double>(triangles) / 4.0)));
    std::vector<float> p;
    std::vector<u32> idx;
    for (u32 face = 0; face < 2; ++face) {
        const u32 first = static_cast<u32>(p.size() / 3);
        for (u32 j = 0; j <= n; ++j) {
            for (u32 i = 0; i <= n; ++i) {
                p.push_back(4.0f * static_cast<float>(i) / static_cast<float>(n));
                p.push_back(3.0f * static_cast<float>(j) / static_cast<float>(n));
                p.push_back(face == 0 ? -0.1f : 0.1f);
            }
        }
        for (u32 j = 0; j < n; ++j) {
            for (u32 i = 0; i < n; ++i) {
                const u32 q = first + j * (n + 1) + i;
                for (const u32 k : {q, q + 1, q + n + 2, q, q + n + 2, q + n + 1}) idx.push_back(k);
            }
        }
    }
    std::vector<u8> bin;
    geometry::testing::append(bin, p);
    geometry::testing::append(bin, idx);
    const usize points = p.size() * sizeof(float), indices = idx.size() * sizeof(u32);
    char json[1000];
    std::snprintf(json, sizeof json,
                  R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":%zu}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu}],"accessors":[{"bufferView":0,"componentType":5126,"count":%zu,"type":"VEC3","min":[0,0,-0.1],"max":[4,3,0.1]},{"bufferView":1,"componentType":5125,"count":%zu,"type":"SCALAR"}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})",
                  points + indices, points, points, indices, p.size() / 3, idx.size());
    const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
}
// The way placement `e` breaks: 0 its kit's own, 1 its first other...
usize way_of(const world::Scene& scene, const world::Entity& e) {
    const world::Kit& kit = *scene.find_kit(e.kit);
    const world::Kit* const way = scene.kit_of(e);
    for (usize i = 0; i < kit.other_cuts.size(); ++i) {
        if (way == &kit.other_cuts[i]) return i + 1;
    }
    return 0;
}
// The box round a kit's pieces but the whole look, by their hulls as they are placed.
std::pair<Vec3, Vec3> box_of_pieces(const world::Kit& kit) {
    Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    for (const world::KitPiece& p : kit.pieces) {
        if (p.whole) continue;
        for (const Vec3& q : p.hull) {
            const Vec3 t = rotate(p.transform.rotation, Vec3{q.x * p.transform.scale.x, q.y * p.transform.scale.y, q.z * p.transform.scale.z});
            const Vec3 at{static_cast<float>(p.transform.position.x) + t.x, static_cast<float>(p.transform.position.y) + t.y, static_cast<float>(p.transform.position.z) + t.z};
            lo = {std::min(lo.x, at.x), std::min(lo.y, at.y), std::min(lo.z, at.z)};
            hi = {std::max(hi.x, at.x), std::max(hi.y, at.y), std::max(hi.z, at.z)};
        }
    }
    return {lo, hi};
}
} // namespace

GIANT_TEST("building sets break in different ways: every piece file in four, cut to length too, walls side by side unlike, kept by a save and a new export") {
    Fixture f;
    write_house_kit(f.folder, 1);
    GIANT_CHECK(f.run("make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(f.folder)}}).ok);
    // (80 m of whole walls, then a house no module fits.)
    GIANT_CHECK(f.run("build_walls", {{"set", "kit"}, {"points", {{0, 0, -40}, {80, 0, -40}}}, {"corners", false}}).ok);
    GIANT_CHECK(f.run("build_building", house_at(0, 12.7, 9.3, "gable")).ok);
    usize cut_to_length = 0, files = 0;
    const auto check = [&](const world::Scene& scene) {
        for (const world::Kit& k : scene.kits) {
            if (!k.pieces[0].whole || k.pieces[0].mesh.starts_with('@')) continue; // (a made gable or hip: of wedges)
            ++files;
            cut_to_length += k.name.find(" cut ") != std::string::npos ? 1u : 0u;
            GIANT_CHECK(k.other_cuts.size() == 3 && k.in_turn && k.cuts == 0);
            const auto [lo, hi] = box_of_pieces(k);
            std::set<u32> cuts{world::kit_cut(k)};
            for (const world::Kit& way : k.other_cuts) {
                // The same whole look, the pieces others, standing where and as the first way's do.
                GIANT_CHECK(way.pieces.size() > 2 && way.pieces[0] == k.pieces[0] && way.breakable && !(way.pieces == k.pieces));
                const auto [low, high] = box_of_pieces(way);
                GIANT_CHECK(length(low - lo) < 0.002f && length(high - hi) < 0.002f);
                cuts.insert(world::kit_cut(way));
                for (const world::KitPiece& p : way.pieces) GIANT_CHECK((p.whole || !p.hull.empty()) && f.meshes.find(p.mesh) != nullptr);
            }
            GIANT_CHECK(cuts.size() == 4 && cuts.count(0) == 0);
        }
    };
    check(f.state.scene);
    GIANT_CHECK(files >= 5 && cut_to_length >= 2);
    // The row of walls: all four ways, never three alike.
    std::vector<usize> ways;
    std::array<usize, 4> times{};
    for (const world::Entity& e : f.state.scene.entities()) {
        if (e.transform.position.z != -40.0 || e.name != "wall") continue;
        ways.push_back(way_of(f.state.scene, e));
        ++times[ways.back()];
    }
    GIANT_CHECK(ways.size() == 20);
    for (usize i = 2; i < ways.size(); ++i) GIANT_CHECK(!(ways[i] == ways[i - 1] && ways[i] == ways[i - 2]));
    for (const usize t : times) GIANT_CHECK(t >= 3 && t <= 7);
    // Saved, loaded: the same. Exported anew: cut again in as many.
    const std::string scene = f.file("kept.giantscene");
    GIANT_CHECK(f.run("save_scene", {{"path", scene}}).ok);
    const std::vector<world::Kit> before = f.state.scene.kits;
    GIANT_CHECK(f.run("load_scene", {{"path", scene}}).ok && f.state.scene.kits == before);
    write_mapped(f.folder / "Wall_0.glb", {0, 0, -0.1f}, {4, 3.1f, 0.1f}, false, 2.0f, 1.5f);
    const ai::CommandResult again = f.run("load_scene", {{"path", scene}});
    GIANT_CHECK(again.ok && again.value.contains("kits_cut_again") && !(f.state.scene.kits == before));
    check(f.state.scene);
}

GIANT_TEST("building sets break in different ways: heavy files share what memory their ways may take, the same in the background") {
    Fixture now, later;
    Json files = Json::array(), pieces = Json::array();
    // (Each about 60,000 triangles: 31 MB a way. One in four ways, five in two, the rest in one.)
    constexpr int k_files = 8;
    for (int i = 0; i < k_files; ++i) {
        const std::string name = "Wall_" + std::to_string(i) + ".glb";
        write_heavy_wall(now.folder / name, 60000);
        files.push_back(now.file(name.c_str()));
        pieces.push_back({{"role", "wall"}, {"at", at(5.0 * i, 0, 0)}, {"variant", i}});
    }
    const Json make = {{"name", "heavy"}, {"files", files}, {"fill", false}};
    const Json place = {{"set", "heavy"}, {"pieces", pieces}};
    GIANT_CHECK(now.run("make_building_set", make).ok && now.run("place_building_pieces", place).ok);
    std::vector<usize> ways;
    for (const world::Entity& e : now.state.scene.entities()) {
        const world::Kit& k = *now.state.scene.find_kit(e.kit);
        GIANT_CHECK(k.pieces.size() > 2 && k.pieces[0].whole);
        ways.push_back(k.other_cuts.size() + 1);
        // (Fewer than suit it is said, so a new export of the file does not cut it in more.)
        GIANT_CHECK(k.cuts == (ways.back() == 2 ? 2u : 0u));
    }
    GIANT_CHECK(ways == std::vector<usize>({4, 2, 2, 2, 2, 2, 1, 1}));
    // One of them cut to a length breaks in its file's ways, and takes no more of the rest.
    const Json row = {{"set", "heavy"}, {"points", {{0, 0, 9}, {10, 0, 9}}}, {"corners", false}};
    GIANT_CHECK(now.run("build_walls", row).ok);
    usize cut_to_length = 0;
    for (const world::Kit& k : now.state.scene.kits) {
        const usize cut = k.name.find(" cut ");
        if (cut == std::string::npos) continue;
        ++cut_to_length;
        const world::Kit* const of = now.state.scene.find_kit(k.name.substr(0, cut));
        GIANT_CHECK(of != nullptr && k.other_cuts.size() == of->other_cuts.size() && k.in_turn == of->in_turn && k.cuts == of->cuts);
    }
    GIANT_CHECK(cut_to_length == 1 && now.state.scene.kits.size() == k_files + 1);
    const usize meshes = now.meshes.meshes().size();
    // In the background, all asked for before any file is read: as many each, no more made than those kits use, none by a frame.
    (void)build_when_ready(later.commands, later.state, "make_building_set", make);
    (void)build_when_ready(later.commands, later.state, "place_building_pieces", place);
    GIANT_CHECK(frames_until_built(later, 600000) < 600000);
    (void)build_when_ready(later.commands, later.state, "build_walls", row);
    GIANT_CHECK(frames_until_built(later, 600000) < 600000);
    GIANT_CHECK(world::save_scene(later.state.scene) == world::save_scene(now.state.scene) && later.meshes.meshes().size() == meshes && later.meshes.read_here() == 0);
}

GIANT_TEST("building sets break in different ways: a wall cut to length in an older scene stands by its source cut anew; each role's first file is ready in every way first") {
    Fixture f;
    write_house_kit(f.folder, 12); // 50 files
    GIANT_CHECK(f.run("make_building_set", {{"name", "kit"}, {"folder", path_to_utf8(f.folder)}}).ok);
    const Json wall = {{"set", "kit"}, {"points", {{0, 0, 0}, {2, 0, 0}}}, {"corners", false}};
    GIANT_CHECK(f.run("build_walls", wall).ok);
    // (As a scene made before there were other ways has it: one way, and the wall it was cut from gone.)
    const std::string name = f.state.scene.entities().back().kit;
    GIANT_CHECK(name.find(" cut ") != std::string::npos);
    world::Kit& old = *f.state.scene.find_kit(name);
    old.other_cuts = {};
    old.in_turn = false;
    std::erase_if(f.state.scene.kits, [&](const world::Kit& k) { return k.name == name.substr(0, name.find(" cut ")); });
    const ai::CommandResult again = f.run("build_walls", wall);
    if (!again.ok) std::printf("  %s\n", again.error.c_str());
    GIANT_CHECK(again.ok && f.state.scene.entities().back().kit == name && f.state.scene.find_kit(name)->other_cuts.empty());

    // The Build tool in hand: the first wall, window, door, floor and roof in all four ways before the others in one.
    Fixture warm;
    warm.state.scene.building_sets = f.state.scene.building_sets;
    for (const world::Kit& k : f.state.scene.kits) {
        if (k.pieces[0].mesh.starts_with('@')) warm.state.scene.kits.push_back(k); // (the made ones)
    }
    warm.state.tool.build_set = "kit";
    warm.state.tool.kind = ViewportTool::Kind::build;
    std::vector<std::string> firsts;
    std::set<world::BuildingRole> roles;
    for (const world::BuildingPiece& p : f.state.scene.building_sets[0].pieces) {
        if (!p.mesh.empty() && roles.insert(p.role).second) firsts.push_back(p.mesh);
    }
    GIANT_CHECK(firsts.size() >= 5);
    const auto ready = [&](const std::string& file, u32 way) {
        const MeshLibrary::Mesh* const mesh = warm.meshes.find(file);
        return mesh != nullptr && warm.meshes.ready_cut(building_piece_cut(*mesh, way)) != nullptr;
    };
    // (What is on its way, in the order it is made in: read at the frame the first cuts are asked for.)
    std::vector<std::string> order;
    for (int i = 0; i < 60000 && order.empty(); ++i) {
        warm.meshes.poll();
        building_frame(warm.commands, warm.state);
        if (warm.state.building_loads->warm_next >= 16) {
            for (const auto& [path, how] : warm.meshes.loading()) {
                if (path.find(world::k_cut_mesh_marker) != std::string::npos) order.push_back(path);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // (Some of the first files' may be there already.)
    usize there = 0, left = 0;
    for (const std::string& file : firsts) {
        for (u32 way = 0; way < 4; ++way) there += ready(file, way) ? 1u : 0u;
    }
    bool others = false;
    for (const std::string& path : order) {
        const bool of_first = std::any_of(firsts.begin(), firsts.end(), [&](const std::string& file) { return path.starts_with(file + std::string(world::k_cut_mesh_marker)); });
        GIANT_CHECK(!(of_first && others));
        others = others || !of_first;
        left += of_first ? 1u : 0u;
    }
    GIANT_CHECK(others && there + left == firsts.size() * 4);
    // All read and cut: light files in every way while half of what those may take lasts, no more than that.
    GIANT_CHECK(frames_until_built(warm) < 60000 && warm.meshes.read_here() == 0);
    usize in_four = 0, in_one = 0;
    for (const world::BuildingPiece& p : f.state.scene.building_sets[0].pieces) {
        if (p.mesh.empty()) continue;
        in_one += ready(p.mesh, 0) ? 1u : 0u;
        in_four += ready(p.mesh, 3) ? 1u : 0u;
    }
    GIANT_CHECK(in_one == 50 && in_four == static_cast<usize>(k_most_ways_mb * 0.5 / (3.0 * way_megabytes(4))));
    // Put away they stay and count; of a set put away before any was cut, none does.
    const double mb = warm.state.building_loads->warm_mb;
    GIANT_CHECK(mb > 28.0 * 3.0 * 1.5 && mb <= k_most_ways_mb * 0.5);
    warm.state.tool.kind = ViewportTool::Kind::position;
    building_frame(warm.commands, warm.state);
    GIANT_CHECK(warm.state.building_loads->warm_mb == mb);
    Fixture away;
    away.state.scene.building_sets = f.state.scene.building_sets;
    for (const world::BuildingPiece& p : f.state.scene.building_sets[0].pieces) {
        if (!p.mesh.empty()) GIANT_CHECK(away.meshes.load(p.mesh).mesh != nullptr);
    }
    away.state.tool.build_set = "kit";
    away.state.tool.kind = ViewportTool::Kind::build;
    building_frame(away.commands, away.state);
    GIANT_CHECK(away.state.building_loads->warm_mb > 20.0);
    away.state.tool.kind = ViewportTool::Kind::position;
    building_frame(away.commands, away.state);
    GIANT_CHECK(away.state.building_loads->warm_mb < 1e-6 && away.state.building_loads->warm_made.empty());
}

GIANT_TEST("building pieces break: a roof file exported anew on a sagging house: its pieces stay where the bent roof is") {
    BreakFixture f;
    register_living_building_commands(f.commands, f.state);
    fs::create_directories(f.folder / "bent");
    const auto write = [&](float thick) {
        write_boxes(f.folder / "bent" / "Wall.glb", {{{0, 0, -0.1f}, {4, 3, 0.1f}}});
        write_boxes(f.folder / "bent" / "Floor.glb", {{{0, -0.2f, 0}, {4, 0, 4}}});
        write_boxes(f.folder / "bent" / "Roof.glb", {{{0, 0, 0}, {4, thick, 4}}});
    };
    write(0.15f);
    GIANT_CHECK(f.run("make_building_set", {{"name", "bent"}, {"files", {f.file("bent/Wall.glb"), f.file("bent/Floor.glb"), f.file("bent/Roof.glb")}}, {"width", 4}, {"height", 3}}).ok);
    const ai::CommandResult r = f.run("add_building", {{"set", "bent"}, {"points", {at(0, 0, 0), at(0, 0, 8), at(12, 0, 8), at(12, 0, 0)}}, {"storeys", 1}, {"roof", "gable"}, {"roof_tiles", false}, {"sag", 0.9}});
    if (!r.ok) std::printf("  add_building: %s\n", r.error.c_str());
    GIANT_CHECK(r.ok);
    std::map<std::string, world::Kit> before;
    for (const world::Kit& k : f.state.scene.kits) {
        if (made_for_a_roof(k.name) && k.name.find("Roof") != std::string::npos && k.pieces.size() > 1 && k.pieces[0].whole) before.emplace(k.name, k);
    }
    std::printf("  %zu bent roof kits cut to break\n", before.size());
    GIANT_CHECK(before.size() >= 3);
    const std::string scene = f.file("bent.giantscene");
    GIANT_CHECK(f.run("save_scene", {{"path", scene}}).ok);
    write(0.16f);
    const ai::CommandResult loaded = f.run("load_scene", {{"path", scene}});
    GIANT_CHECK(loaded.ok && loaded.value.contains("kits_cut_again"));
    double worst = 0.0, sunk = 0.0;
    for (const auto& [name, was] : before) {
        const world::Kit* now = f.state.scene.find_kit(name);
        GIANT_CHECK(now != nullptr && now->pieces[0].mesh == was.pieces[0].mesh && f.state.meshes->find(now->pieces[0].mesh) != nullptr);
        if (now == nullptr) continue;
        // (Cut a little otherwise: each piece has one of before near it, no lower and no higher than that.)
        for (const world::KitPiece& p : now->pieces) {
            if (p.whole) continue;
            double nearest = 1e9, off = 1e9;
            for (const world::KitPiece& q : was.pieces) {
                const double level = std::hypot(p.transform.position.x - q.transform.position.x, p.transform.position.z - q.transform.position.z);
                if (!q.whole && level < nearest) nearest = level, off = std::abs(p.transform.position.y - q.transform.position.y);
            }
            worst = std::max(worst, off - 0.4 * nearest); // (the roof hangs that steeply at its ends)
        }
        for (const world::KitPiece& q : was.pieces) sunk = std::max(sunk, q.whole ? 0.0 : std::abs(q.transform.position.y));
    }
    std::printf("  pieces up to %.3f m off the roof as it was; the roof hangs by up to %.3f m there\n", worst, sunk);
    GIANT_CHECK(worst < 0.05 && sunk > 0.4);
}
