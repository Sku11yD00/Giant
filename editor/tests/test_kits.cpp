// Kits and decals through the commands, and what the renderer is handed.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/scene_render.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include "giant/rhi/rhi.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>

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
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
};
} // namespace

GIANT_TEST("kits: made from entities, placed, changed, and undone") {
    Fixture f;
    const auto wall = f.run("create_entity", {{"name", "wall"}, {"position", {10, 0, 0}}, {"scale", {4, 3, 0.2}}});
    const auto door = f.run("create_entity", {{"name", "door"}, {"position", {11, 0, 0}}, {"base_color", {0.4, 0.2, 0.1}}});
    GIANT_CHECK(wall.ok && door.ok);
    const u64 wall_id = wall.value["id"].get<u64>();
    const u64 door_id = door.value["id"].get<u64>();
    const auto made = f.run("create_kit", {{"name", "house"}, {"from_entities", {wall_id, door_id}}, {"replace_entities", true}});
    GIANT_CHECK(made.ok);
    GIANT_CHECK(made.value["pieces"] == 2 && made.value["placements"] == 1);
    GIANT_CHECK(f.state.scene.size() == 1); // the two became one placement
    const world::Kit* house = f.state.scene.find_kit("house");
    GIANT_CHECK(house != nullptr && house->pieces.size() == 2);
    GIANT_CHECK(house->pieces[1].transform.position.x == 1.0); // relative to the wall, the origin

    // Placing it again, and the name and shape checks.
    const auto placed = f.run("create_entities", {{"entities", {{{"kit", "house"}, {"position", {0, 0, 50}}},
                                                                {{"kit", "house"}, {"position", {0, 0, 80}}}}}});
    GIANT_CHECK(placed.ok);
    GIANT_CHECK(!f.run("create_entity", {{"kit", "castle"}}).ok);
    GIANT_CHECK(!f.run("create_kit", {{"name", "house"}, {"pieces", {Json::object()}}}).ok); // exists
    GIANT_CHECK(!f.run("create_kit", {{"name", "nest"}, {"from_entities", {placed.value["ids"][0]}}}).ok);
    GIANT_CHECK(!f.run("create_kit", {{"name", "x"}}).ok); // no pieces
    GIANT_CHECK(f.run("list_kits").value["kits"][0]["placements"] == 3);
    GIANT_CHECK(!f.run("delete_kit", {{"name", "house"}}).ok); // in use

    // Changing the kit changes every placement.
    GIANT_CHECK(f.run("create_kit", {{"name", "house"}, {"replace", true},
                                     {"pieces", {{{"shape", "sphere"}}, {{"shape", "cube"}}, {{"shape", "plane"}}}}}).ok);
    GIANT_CHECK(f.run("get_kit", {{"name", "house"}}).value["pieces"].size() == 3);
    // (What a kit reads back makes it again, its automatic grime still automatic.)
    const Json again = f.run("get_kit", {{"name", "house"}}).value["pieces"];
    GIANT_CHECK(f.run("create_kit", {{"name", "house again"}, {"pieces", again}}).ok);
    GIANT_CHECK(f.run("get_kit", {{"name", "house again"}}).value["pieces"] == again && again[0]["grime"]["copy_tone"].is_null());
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.commands.undo()); // back to two pieces
    GIANT_CHECK(f.state.scene.find_kit("house")->pieces.size() == 2);
    GIANT_CHECK(f.commands.undo()); // the two placements
    GIANT_CHECK(f.commands.undo()); // the kit, and the wall and door come back
    GIANT_CHECK(f.state.scene.kits.empty());
    GIANT_CHECK(f.state.scene.find(wall_id) != nullptr && f.state.scene.find(door_id) != nullptr);
    GIANT_CHECK(f.state.scene.size() == 2);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.state.scene.size() == 1 && f.state.scene.find(wall_id) == nullptr);

    // Kits survive a save and load.
    const std::string path = (std::filesystem::temp_directory_path() / "giant_kits.scene.json").string();
    GIANT_CHECK(f.run("save_scene", {{"path", path}}).ok);
    Fixture g;
    GIANT_CHECK(g.run("load_scene", {{"path", path}}).ok);
    GIANT_CHECK(g.state.scene.find_kit("house") != nullptr && g.state.scene.size() == 1);
    std::filesystem::remove(path);
}

GIANT_TEST("kits: a placement draws its pieces where the kit is, sharing materials") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    world::Scene scene;
    world::Kit kit;
    kit.name = "post";
    world::KitPiece base;
    base.transform.position = {1.0, 0.0, 0.0};
    world::KitPiece top = base;
    top.shape = world::Shape::sphere;
    top.transform.position = {0.0, 2.0, 0.0};
    world::KitPiece stain;
    stain.shape = world::Shape::decal;
    stain.transform.scale = {2.0f, 1.0f, 2.0f};
    kit.pieces = {base, top, stain};
    scene.kits.push_back(kit);
    for (int i = 0; i < 100; ++i) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "post";
        e.transform.position = {static_cast<double>(i) * 10.0, 0.0, 0.0};
        e.transform.rotation = quat_from_euler({0.0f, 90.0f, 0.0f}); // yaw: +X turns to -Z
        e.transform.scale = {2.0f, 2.0f, 2.0f};
        scene.add(e);
    }
    world::Entity lost;
    lost.shape = world::Shape::kit;
    lost.kit = "missing";
    scene.add(lost);
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.instances.size() == 200 && frame.decals.size() == 100);
    GIANT_CHECK(frame.materials.size() == 1); // every piece has the default look
    // The first piece of the placement at x = 30: 1 m along the kit's x,
    // scaled by 2 and turned by the yaw.
    const render::Instance& i = frame.instances[6];
    GIANT_CHECK(std::fabs(i.position.x - 30.0) < 1e-4 && std::fabs(i.position.z + 2.0) < 1e-4);
    GIANT_CHECK(i.scale.x == 2.0f);
    GIANT_CHECK(frame.decals[3].size.x == 4.0f);
}

GIANT_TEST("decals: a hole's depth set, read back, refused out of range, kept and drawn") {
    Fixture f;
    const auto made = f.run("create_entity", {{"shape", "decal"}, {"scale", {2, 1, 2}},
                                              {"decal", {{"shape", "splat"}, {"depth", 0.25}}}});
    GIANT_CHECK(made.ok);
    const u64 id = made.value["id"].get<u64>();
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["decal"]["depth"] == 0.25);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"decal", {{"depth", 150}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"decal", {{"depth", -1}}}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"decal", {{"depth", 0.5}}}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->decal.depth == 0.5f);
    // Kept when the shape changes away from decal, as the rest of the decal is.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"shape", "cube"}}).ok);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["decal"]["depth"] == 0.5);
    GIANT_CHECK(f.commands.undo());

    // Drawn with its depth, alone and as a kit's piece; a kit piece's new depth redraws.
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    world::Kit kit;
    kit.name = "pit";
    world::KitPiece pit;
    pit.shape = world::Shape::decal;
    pit.decal.depth = 1.5f;
    kit.pieces = {pit};
    f.state.scene.kits.push_back(kit);
    world::Entity placed;
    placed.shape = world::Shape::kit;
    placed.kit = "pit";
    placed.transform.position = {20.0, 0.0, 0.0};
    f.state.scene.add(placed);
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    scene_frame(f.state.scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.decals.size() == 2);
    bool alone = false, piece = false;
    for (const render::Decal& d : frame.decals) {
        alone = alone || d.depth == 0.5f;
        piece = piece || d.depth == 1.5f;
    }
    GIANT_CHECK(alone && piece);
    f.state.scene.kits[0].pieces[0].decal.depth = 3.0f;
    scene_frame(f.state.scene, *renderer, meshes, frame);
    bool redrawn = false;
    for (const render::Decal& d : frame.decals) redrawn = redrawn || d.depth == 3.0f;
    GIANT_CHECK(redrawn);
}

GIANT_TEST("kits: placed many times in a cell, each piece's look counted once per placement; gone, their looks go") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    world::Scene scene;
    world::Kit kit;
    kit.name = "desk";
    world::KitPiece top;
    top.transform.position = {0.0, 0.75, 0.0};
    top.transform.scale = {1.6f, 0.05f, 0.8f};
    world::KitPiece leg = top;
    leg.transform.position = {0.7, 0.35, 0.3};
    leg.transform.scale = {0.05f, 0.7f, 0.05f};
    leg.material.base_color = {0.9f, 0.1f, 0.1f};
    world::KitPiece lamp = top;
    lamp.shape = world::Shape::sphere;
    lamp.transform.position = {0.5, 1.0, 0.0};
    lamp.lamp.on = true;
    kit.pieces = {top, leg, lamp};
    scene.kits.push_back(kit);
    world::Entity plain; // something else in the cell, with the default look
    plain.transform.position = {20.0, 0.0, 20.0};
    scene.add(plain);
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 1);
    std::vector<world::EntityId> desks;
    for (int i = 0; i < 3; ++i) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "desk";
        e.transform.position = {2.0 + 3.0 * i, 0.0, 5.0};
        e.transform.rotation = quat_from_euler({0.0f, 30.0f * float(i), 0.0f});
        desks.push_back(scene.add(e));
    }
    scene_frame(scene, *renderer, meshes, frame);
    const auto drawn = [&] {
        usize n = 0;
        for (const render::Instance& i : frame.instances) n += i.mesh != render::k_no_mesh ? 1 : 0;
        return n;
    };
    GIANT_CHECK(drawn() == 1 + 9 && frame.lights.size() == 3);
    GIANT_CHECK(frame.materials.size() == 2);
    u32 red = ~0u;
    for (u32 m = 0; m < frame.materials.size(); ++m)
        if (frame.materials[m].base_color.x > 0.5f) red = m;
    GIANT_CHECK(red != ~0u && frame.users[red] == 3);
    GIANT_CHECK(frame.users[red == 0 ? 1 : 0] == 1 + 6);
    // Each copy of a piece has a tone of its own (render::Instance::seed): no two placements alike.
    std::vector<u32> seeds;
    for (const render::Instance& inst : frame.instances)
        if (inst.mesh != render::k_no_mesh) seeds.push_back(inst.seed);
    std::sort(seeds.begin(), seeds.end());
    GIANT_CHECK(seeds.size() == 10 && seeds.front() != 0 && std::adjacent_find(seeds.begin(), seeds.end()) == seeds.end());
    // Each placement's pieces where the kit puts them (its leg turned with it).
    for (int i = 0; i < 3; ++i) {
        const world::Entity* e = scene.find(desks[static_cast<usize>(i)]);
        const world::Transform want = place(e->transform, kit.pieces[1].transform);
        bool found = false;
        for (const render::Instance& inst : frame.instances) {
            found = found || (inst.material == red && std::fabs(inst.position.x - want.position.x) < 1e-5 &&
                              std::fabs(inst.position.z - want.position.z) < 1e-5 && inst.scale == want.scale &&
                              std::fabs(inst.rotation.x * want.rotation.x + inst.rotation.y * want.rotation.y + inst.rotation.z * want.rotation.z + inst.rotation.w * want.rotation.w) > 0.99999f);
        }
        GIANT_CHECK(found);
    }
    // Gone: the red look loses its users (no longer drawn as such: SceneFrame compacts in time).
    for (const world::EntityId id : desks) scene.remove(id);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(drawn() == 1 && frame.lights.empty());
    GIANT_CHECK(frame.materials.size() == 1 || frame.users[red] == 0);
}

GIANT_TEST("scene frame: many cells changed at once are rebuilt a budget's worth a frame, a scene made anew at once") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    world::Scene scene;
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    frame.rebuild_instances_per_frame = 10;
    const auto fill = [&](double x) {
        for (int i = 0; i < 12; ++i) {
            world::Entity e;
            e.transform.position = {x + i, 0.0, 0.0};
            scene.add(e);
        }
    };
    fill(0.0);
    fill(1000.0);
    fill(2000.0);
    scene_frame(scene, *renderer, meshes, frame); // (the first: made anew, all at once)
    GIANT_CHECK(frame.instances.size() >= 36 && frame.cells_waiting == 0);
    fill(5.0 + 0.5);
    fill(1005.5);
    fill(2005.5);
    usize drawn = 0;
    for (const render::Instance& i : frame.instances) drawn += i.mesh != render::k_no_mesh ? 1 : 0;
    GIANT_CHECK(drawn == 36);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.cells_waiting == 2); // one cell of 24 (past the budget), two waiting
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.cells_waiting == 1);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.cells_waiting == 0);
    drawn = 0;
    for (const render::Instance& i : frame.instances) drawn += i.mesh != render::k_no_mesh ? 1 : 0;
    GIANT_CHECK(drawn == 72);
    // One waiting past k_cell_most_waits frames is rebuilt whatever comes (others changing every frame).
    frame.rebuild_instances_per_frame = 1;
    std::vector<world::EntityId> busy;
    for (int k = 0; k < 40; ++k) {
        world::Entity e;
        e.transform.position = {5000.0 + k, 0.0, 0.0};
        busy.push_back(scene.add(e));
    }
    fill(3000.0);
    int frames = 0;
    for (; frames < 40; ++frames) {
        // (Something changing every frame elsewhere.)
        world::Entity* b = scene.modify(busy[0]); // (noted as changed)
        b->transform.position.y += 0.01;
        scene_frame(scene, *renderer, meshes, frame);
        if (frame.cells_waiting == 0) break;
    }
    GIANT_CHECK(frames <= int(SceneFrame::k_cell_most_waits) + 2);
}

GIANT_TEST("kits: a pre-cut kit placed whole draws its whole look alone, however many are placed") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    world::Scene scene;
    world::Kit kit;
    kit.name = "wall";
    world::KitPiece whole;
    whole.whole = true;
    whole.transform.scale = {2.0f, 2.0f, 0.2f};
    world::KitPiece half;
    half.transform.scale = {1.0f, 2.0f, 0.2f};
    half.lamp.on = true; // (a piece not drawn gives no light)
    world::KitPiece quarter = half;
    quarter.parent = 1;
    kit.pieces = {whole, half, quarter};
    scene.kits.push_back(kit);
    std::vector<world::EntityId> walls;
    for (int i = 0; i < 3; ++i) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "wall";
        e.transform.position = {2.0 + 4.0 * i, 0.0, 5.0};
        walls.push_back(scene.add(e));
    }
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    const auto whole_alone = [&] {
        usize n = 0;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == render::k_no_mesh) continue;
            if (!(i.scale == whole.transform.scale)) return false;
            ++n;
        }
        return n == 3 && frame.lights.empty();
    };
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(whole_alone());
    scene.modify(walls[1])->transform.position.y += 1.0; // (moved in place: as many as were made)
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(whole_alone());
}

GIANT_TEST("kits: a pre-cut breakable file makes a breakable kit of its levels, its problems said") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_precut_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    std::ofstream(dir / "house.gltf") << geometry::testing::k_breakable_house;
    Fixture f;
    const std::string file = MeshLibrary::normalize((dir / "house.gltf").string());
    const auto made = f.run("create_kit", {{"name", "house"}, {"from_file", file}});
    GIANT_CHECK(made.ok);
    if (made.ok) {
        GIANT_CHECK(made.value["pieces"] == 6 && made.value["whole"] == true);
        GIANT_CHECK(made.value["levels"] == Json::array({3, 2, 0, 0})); // left, right, tiny; right's two halves
        GIANT_CHECK(made.value["problems"].size() >= 3); // Wall, L3_lost, L1_tiny (and its material)
        const world::Kit* kit = f.state.scene.find_kit("house");
        GIANT_CHECK(kit != nullptr && kit->breakable && kit->pieces.size() == 6);
        if (kit != nullptr && kit->pieces.size() == 6) {
            GIANT_CHECK(kit->pieces[0].whole && kit->pieces[0].hull.empty() && kit->pieces[0].mesh == file + "|House_whole");
            u32 right = world::k_no_parent;
            for (u32 i = 0; i < kit->pieces.size(); ++i) {
                if (kit->pieces[i].name == "L1_right") right = i;
            }
            GIANT_CHECK(right != world::k_no_parent);
            usize halves = 0;
            for (const world::KitPiece& p : kit->pieces) {
                if (p.parent == right) {
                    ++halves;
                    GIANT_CHECK(p.level == 2 && p.hull.size() == 8 && p.shape == world::Shape::mesh);
                }
            }
            GIANT_CHECK(halves == 2);
            if (right != world::k_no_parent) {
                GIANT_CHECK(kit->pieces[right].anchor && kit->pieces[right].material.surface == world::Surface::brick);
            }
        }
        // Placed, and saved with the scene as any kit.
        GIANT_CHECK(f.run("create_entities", {{"entities", {{{"kit", "house"}}}}}).ok);
        // breakable: false says otherwise.
        const auto still = f.run("create_kit", {{"name", "house2"}, {"from_file", file}, {"breakable", false}});
        GIANT_CHECK(still.ok && f.state.scene.find_kit("house2") && !f.state.scene.find_kit("house2")->breakable);
    }
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}
