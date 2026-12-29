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
#include <map>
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

GIANT_TEST("kits: placed walls and cubes are made breakable where they stand, things alike sharing a kit") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_make_breakable_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    std::string wall(geometry::testing::k_breakable_house);
    wall = wall.substr(0, wall.find("\"nodes\":[{")) +
           R"("nodes":[{"name":"Wall","mesh":0,"translation":[0,1.5,0],"scale":[4,3,0.3]}],"scenes":[{"nodes":[0]}],"scene":0})";
    const usize materials = wall.find("\"materials\":["), materials_end = wall.find(']', materials);
    wall = wall.substr(0, materials) + R"("materials":[{"name":"M_RedBrick_01"},{"name":"Unused"}])" + wall.substr(materials_end + 1);
    std::ofstream(dir / "SM_Wall.gltf") << wall;
    const std::string file = MeshLibrary::normalize((dir / "SM_Wall.gltf").string());
    Fixture f;
    const auto placed = f.run("create_entities", {{"entities", {{{"name", "north"}, {"mesh", file}},
                                                                {{"mesh", file}, {"position", {4, 0, 0}}, {"rotation", {{"yaw", 90}}}},
                                                                {{"mesh", file}, {"position", {8, 0, 0}}, {"base_color", {0.1, 0.2, 0.9}}, {"scale", {1, 2, 1}}},
                                                                {{"mesh", file}, {"position", {12, 0, 0}}, {"body", "dynamic"}},
                                                                {{"shape", "cube"}, {"position", {0, 3.1, 0}}, {"scale", {4, 0.2, 4}}, {"surface", "concrete"}},
                                                                {{"shape", "cube"}, {"position", {4, 3.1, 0}}, {"scale", {4, 0.2, 4}}, {"surface", "concrete"}},
                                                                {{"shape", "cube"}, {"position", {0, -1, 0}}, {"scale", {500, 1, 500}}},
                                                                {{"mesh", (dir / "none.gltf").string()}},
                                                                {{"shape", "sphere"}}}}});
    GIANT_CHECK(!placed.ok); // (a file that is not there is refused as it is placed)
    const auto ids = f.run("create_entities", {{"entities", {{{"name", "north"}, {"mesh", file}},
                                                             {{"mesh", file}, {"position", {4, 0, 0}}, {"rotation", {{"yaw", 90}}}},
                                                             {{"mesh", file}, {"position", {8, 0, 0}}, {"base_color", {0.1, 0.2, 0.9}}, {"scale", {1, 2, 1}}},
                                                             {{"mesh", file}, {"position", {12, 0, 0}}, {"body", "dynamic"}},
                                                             {{"shape", "cube"}, {"position", {0, 3.1, 0}}, {"scale", {4, 0.2, 4}}, {"surface", "concrete"}},
                                                             {{"shape", "cube"}, {"position", {4, 3.1, 0}}, {"scale", {4, 0.2, 4}}, {"surface", "concrete"}},
                                                             {{"shape", "cube"}, {"position", {0, -1, 0}}, {"scale", {500, 1, 500}}},
                                                             {{"shape", "sphere"}}}}});
    GIANT_CHECK(ids.ok);
    if (!ids.ok) return;
    const auto id = [&](usize i) { return ids.value["ids"][i].get<world::EntityId>(); };
    const std::vector<world::Entity> before = f.state.scene.entities();
    GIANT_CHECK(!f.run("make_breakable").ok && !f.run("make_breakable", {{"all", false}}).ok && !f.run("make_breakable", {{"ids", {99999}}}).ok);
    const auto made = f.run("make_breakable", {{"all", true}});
    GIANT_CHECK(made.ok);
    GIANT_CHECK(made.value["made"] == 5 && made.value["kits"].size() == 3 && made.value["left"] == 0 && made.value["problems"].empty());
    GIANT_CHECK(made.value["skipped"]["moves"] == 1 && made.value["skipped"]["over 60 m"] == 1 && made.value["skipped"]["not a mesh or a cube"] == 1);
    const world::Entity &north = *f.state.scene.find(id(0)), &blue = *f.state.scene.find(id(2)), &slab = *f.state.scene.find(id(4));
    GIANT_CHECK(north.shape == world::Shape::kit && north.kit == "SM_Wall" && north.name == "north" && north.transform == before[0].transform);
    GIANT_CHECK(f.state.scene.find(id(1))->kit == "SM_Wall" && blue.kit == "SM_Wall 2" && blue.transform == before[2].transform);
    GIANT_CHECK(slab.kit == "Blocks" && f.state.scene.find(id(5))->kit == "Blocks" && f.state.scene.find(id(3))->shape == world::Shape::mesh);
    const world::Kit &brick = *f.state.scene.find_kit("SM_Wall"), &tinted = *f.state.scene.find_kit("SM_Wall 2"), &blocks = *f.state.scene.find_kit("Blocks");
    GIANT_CHECK(brick.breakable && world::has_whole(brick) && brick.pieces.size() > 40 && brick.pieces[1].material.surface == world::Surface::brick);
    GIANT_CHECK(tinted.pieces.size() == brick.pieces.size() && tinted.pieces[0].material.base_color.z == 0.9f && tinted.pieces[1].material.surface == world::Surface::brick);
    GIANT_CHECK(blocks.pieces.size() == 17 && blocks.pieces[0].whole && blocks.pieces[1].material.surface == world::Surface::concrete && blocks.pieces[1].transform.scale.y == 1.0f && tinted.own_look && !brick.own_look);
    // Again: nothing left to do. Undone: as they were.
    const auto again = f.run("make_breakable", {{"all", true}});
    GIANT_CHECK(again.ok && again.value["made"] == 0 && again.value["skipped"]["breaks already"] == 5);
    GIANT_CHECK(f.commands.undo() && f.state.scene.kits.empty() && f.state.scene.entities() == before);
    GIANT_CHECK(f.commands.redo() && f.state.scene.find(id(1))->kit == "SM_Wall");
    GIANT_CHECK(f.commands.undo());
    // One new kit a call; said to be wood.
    const auto one = f.run("make_breakable", {{"ids", {id(0), id(1), id(4)}}, {"most_kits", 1}, {"surface", "wood"}});
    GIANT_CHECK(one.ok && one.value["made"] == 2 && one.value["left"] == 1 && f.state.scene.find_kit("SM_Wall")->pieces[2].material.surface == world::Surface::wood);
    // A window in its wall stays glass, whatever the entity says it is of itself; a tint is the wall's.
    // Exported anew, the tint stays. A door a cutscene opens is left alone; a mirror breaks too.
    std::string window(geometry::testing::k_breakable_house);
    window = window.substr(0, window.find("\"nodes\":[{")) +
             R"("nodes":[{"name":"Wall","mesh":0,"translation":[0,1.5,0],"scale":[4,3,0.3]},{"name":"Pane","mesh":1,"translation":[3,1.5,0],"scale":[2,3,0.02]}],"scenes":[{"nodes":[0,1]}],"scene":0})";
    const usize looks = window.find("\"materials\":["), looks_end = window.find(']', looks);
    const std::string geometry_part = window.substr(0, looks), nodes_part = window.substr(looks_end + 1);
    window = geometry_part + R"("materials":[{"name":"M_RedBrick_01"},{"name":"M_Glass","pbrMetallicRoughness":{"baseColorFactor":[0.5,0.6,0.7,1]}}])" + nodes_part;
    std::ofstream(dir / "SM_Window.gltf") << window;
    const std::string pane = MeshLibrary::normalize((dir / "SM_Window.gltf").string());
    Fixture g;
    const auto two = g.run("create_entities", {{"entities", {{{"mesh", pane}}, {{"mesh", pane}, {"position", {9, 0, 0}}, {"base_color", {0.1, 0.2, 0.9}}},
                                                             {{"mesh", pane}, {"position", {18, 0, 0}}, {"mirror", {{"on", true}}}}, {{"mesh", pane}, {"position", {27, 0, 0}}}}}});
    GIANT_CHECK(two.ok);
    if (two.ok) {
        world::Cutscene opens;
        opens.name = "opens";
        opens.tracks.push_back({two.value["ids"][3].get<u64>(), false, false, {}});
        g.state.scene.cutscenes.push_back(opens);
        const auto cut = g.run("make_breakable", {{"all", true}});
        GIANT_CHECK(cut.ok && cut.value["made"] == 3 && !cut.value["skipped"].contains("a mirror") && cut.value["skipped"]["moves"] == 1);
        for (const char* name : {"SM_Window", "SM_Window 2"}) {
            const world::Kit* kit = g.state.scene.find_kit(name);
            GIANT_CHECK(kit != nullptr);
            if (kit == nullptr) continue;
            usize glass = 0, brick_ = 0, blue_ = 0;
            for (const world::KitPiece& p : kit->pieces) {
                if (p.whole) continue;
                glass += p.material.surface == world::Surface::glass ? 1u : 0u;
                brick_ += p.material.surface == world::Surface::brick ? 1u : 0u;
                blue_ += p.material.base_color.z == 0.9f ? 1u : 0u;
                GIANT_CHECK(!(p.material.surface == world::Surface::glass && p.material.base_color.z == 0.9f));
            }
            GIANT_CHECK(glass > 0 && brick_ > 0 && kit->joins && kit->own_look == (kit->name == "SM_Window 2") && blue_ == (kit->own_look ? brick_ : 0));
        }
    }
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

GIANT_TEST("kits: copies of a wall, a block and a mirror each break by one of several cuts, always the same one") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_cut_ways_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    std::string wall(geometry::testing::k_breakable_house);
    wall = wall.substr(0, wall.find("\"nodes\":[{")) +
           R"("nodes":[{"name":"Wall","mesh":0,"translation":[0,1.5,0],"scale":[4,3,0.3]}],"scenes":[{"nodes":[0]}],"scene":0})";
    std::ofstream(dir / "SM_Wall.gltf") << wall;
    const std::string file = MeshLibrary::normalize((dir / "SM_Wall.gltf").string());
    Fixture f;
    Json entities = Json::array();
    for (int i = 0; i < 16; ++i) {
        entities.push_back({{"mesh", file}, {"position", {4 * i, 0, 0}}, {"base_color", {0.1, 0.2, 0.9}}});
        entities.push_back({{"shape", "cube"}, {"position", {4 * i, 3.1, 0}}, {"scale", {4, 0.2, 4}}, {"surface", "concrete"}});
    }
    entities.push_back({{"shape", "cube"}, {"position", {0, 0, 20}}, {"scale", {2, 2, 0.05}}, {"surface", "glass"}});
    const auto placed = f.run("create_entities", {{"entities", entities}});
    GIANT_CHECK(placed.ok);
    if (!placed.ok) return;
    const auto made = f.run("make_breakable", {{"all", true}});
    GIANT_CHECK(made.ok && made.value["kits"].size() == 3 && made.value["problems"].empty() && f.state.scene.kits.size() == 3);
    for (const world::Kit& kit : f.state.scene.kits) {
        GIANT_CHECK(kit.other_cuts.size() == world::default_kit_cuts(kit.pieces.size()) - 1 && kit.other_cuts.size() >= 1);
        for (usize a = 0; a < kit.other_cuts.size(); ++a) {
            const world::Kit& cut = kit.other_cuts[a];
            // As the kit in all but where it is cut: uncut it looks the same.
            GIANT_CHECK(world::has_whole(cut) && cut.pieces[0] == kit.pieces[0] && cut.breakable && cut.own_look == kit.own_look && world::name_of_kit(cut.name) == kit.name);
            GIANT_CHECK(!(cut.pieces == kit.pieces) && (kit.pieces[0].shape != world::Shape::mesh || world::kit_cut(cut) != world::kit_cut(kit)) && cut.pieces[1].material == kit.pieces[1].material);
            for (usize b = 0; b < a; ++b) GIANT_CHECK(!(kit.other_cuts[b].pieces == cut.pieces));
        }
    }
    // Every cut of the blocks fills the slab, no block over another.
    const world::Kit& blocks = *f.state.scene.find_kit("Blocks");
    for (const world::Kit& cut : blocks.other_cuts) {
        float volume = 0.0f;
        for (const world::KitPiece& p : cut.pieces) {
            const Vec3& s = p.transform.scale;
            if (!p.whole) volume += s.x * s.y * s.z;
            if (!p.whole) GIANT_CHECK(s.x > 0.0f && std::fabs(p.transform.position.x) + 0.5 * static_cast<double>(s.x) < 0.50001 && std::fabs(p.transform.position.z) + 0.5 * static_cast<double>(s.z) < 0.50001);
        }
        GIANT_CHECK(std::fabs(volume - 1.0f) < 1e-4f);
    }
    // A row of the wall: every way is used, and the same thing breaks the same after saving and loading.
    std::map<std::string, int> used;
    for (const world::Entity& e : f.state.scene.entities()) ++used[f.state.scene.kit_of(e)->name];
    GIANT_CHECK(used.size() >= 7);
    const auto text = world::save_scene(f.state.scene);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded));
    GIANT_CHECK(loaded.kits == f.state.scene.kits);
    for (const world::Entity& e : f.state.scene.entities()) GIANT_CHECK(*loaded.kit_of(*loaded.find(e.id)) == *f.state.scene.kit_of(e));
    // A setting goes to every way; undone too.
    const std::string name = f.state.scene.kits[0].name;
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", name}, {"breakable", true}, {"strength", 77.0}}).ok && f.state.scene.kits[0].other_cuts[0].strength == 77.0f);
    GIANT_CHECK(f.commands.undo() && f.state.scene.kits[0].other_cuts[0].strength == 0.0f);
    GIANT_CHECK(f.run("get_kit", {{"name", name}}).value["cut_ways"] == f.state.scene.kits[0].other_cuts.size() + 1);
    // Told to be one, or more, or made of a file by name.
    GIANT_CHECK(f.commands.undo() && f.state.scene.kits.empty());
    GIANT_CHECK(f.run("make_breakable", {{"all", true}, {"cut_ways", 1}}).ok && f.state.scene.kits[0].other_cuts.empty());
    const auto kit = f.run("create_kit", {{"name", "wall"}, {"from_file", file}, {"breakable", true}, {"cut_ways", 6}});
    GIANT_CHECK(kit.ok && kit.value["cut"]["ways"] == 6 && f.state.scene.find_kit("wall")->other_cuts.size() == 5);
    const auto again = f.run("create_kit", {{"name", "wall"}, {"from_file", file}, {"replace", true}});
    GIANT_CHECK(again.ok && again.value["cut"] == kit.value["cut"]);
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

GIANT_TEST("kits: what is larger than a wall is cut into more, up to the most a cut makes") {
    const auto counts = [](const Vec3& size, geometry::BreakStyle style = geometry::BreakStyle::courses) {
        u32 pieces = 0, under = 0;
        geometry::default_cut_counts(style, size, pieces, under);
        GIANT_CHECK(pieces * (1 + under) < world::k_max_kit_pieces);
        return pieces;
    };
    GIANT_CHECK(counts({4.0f, 3.0f, 0.3f}) == 24 && counts({0.5f, 0.5f, 0.5f}) == 24 && counts({}) == 24);
    GIANT_CHECK(counts({8.0f, 6.0f, 6.0f}) > 100 && counts({8.0f, 6.0f, 6.0f}) < 150 && counts({12.0f, 16.0f, 9.0f}) == geometry::k_most_cut_pieces);
    GIANT_CHECK(counts({1.0e20f, 1.0e20f, 1.0e20f}) == geometry::k_most_cut_pieces && counts({30.0f, 30.0f, 30.0f}, geometry::BreakStyle::few) == 6);
}

GIANT_TEST("kits: an ordinary mesh file made breakable is cut by what it is made of, unless told otherwise") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_autocut_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    // A brick wall 4 m wide, 3 high, 30 cm thick: a box whose material's name says brick.
    std::string wall(geometry::testing::k_breakable_house);
    const usize nodes = wall.find("\"nodes\":[{");
    wall = wall.substr(0, nodes) +
           R"("nodes":[{"name":"Wall","mesh":0,"translation":[0,1.5,0],"scale":[4,3,0.3]}],"scenes":[{"nodes":[0]}],"scene":0})";
    const usize materials = wall.find("\"materials\":[");
    const usize materials_end = wall.find(']', materials);
    wall = wall.substr(0, materials) + R"("materials":[{"name":"M_RedBrick_01"},{"name":"Unused"}])" + wall.substr(materials_end + 1);
    std::ofstream(dir / "wall.gltf") << wall;
    Fixture f;
    const std::string file = MeshLibrary::normalize((dir / "wall.gltf").string());

    const auto made = f.run("create_kit", {{"name", "wall"}, {"from_file", file}, {"breakable", true}});
    GIANT_CHECK(made.ok);
    if (made.ok) {
        GIANT_CHECK(made.value["cut"]["break_style"] == "courses" && made.value["cut"]["made_of"] == "brick");
        const u32 first = made.value["levels"][0].get<u32>(), second = made.value["levels"][1].get<u32>();
        GIANT_CHECK(first >= 16 && first <= 24 && second >= first * 2);
        GIANT_CHECK(made.value["whole"] == true && made.value["pieces"] == 1 + first + second);
        GIANT_CHECK(made.value["problems"].empty());
        const world::Kit* kit = f.state.scene.find_kit("wall");
        GIANT_CHECK(kit != nullptr && kit->breakable);
        if (kit != nullptr) {
            GIANT_CHECK(kit->pieces[0].whole && kit->pieces[0].mesh == file);
            for (u32 i = 1; i < kit->pieces.size(); ++i) {
                const world::KitPiece& p = kit->pieces[i];
                GIANT_CHECK(!p.whole && p.mesh.find("#cut/courses/") != std::string::npos && p.hull.size() >= 4);
                GIANT_CHECK(p.material.surface == world::Surface::brick);
                // Inside the wall, and cut from a first-level piece a level above.
                GIANT_CHECK(std::abs(p.transform.position.x) <= 2.0 && p.transform.position.y >= 0.0 && p.transform.position.y <= 3.0);
                if (p.level == 2) GIANT_CHECK(p.parent < kit->pieces.size() && kit->pieces[p.parent].level == 1);
                if (p.level == 1) GIANT_CHECK(p.parent == world::k_no_parent);
            }
            // A piece's mesh is made again from its name alone (a scene loaded in another editor:
            // nothing of the cut kept).
            MeshLibrary::forget_cuts();
            MeshLibrary fresh(nullptr);
            const MeshLibrary::Loaded again = fresh.load(kit->pieces[5].mesh);
            const MeshLibrary::Mesh* before = f.state.meshes->find(kit->pieces[5].mesh);
            GIANT_CHECK(again.mesh != nullptr && before != nullptr && again.mesh->triangles == before->triangles);
            // Its cut faces have a look of their own named so, a part beside the brick's.
            GIANT_CHECK(before != nullptr && before->parts.size() == 2);
            GIANT_CHECK(before != nullptr && std::any_of(before->parts.begin(), before->parts.end(), [](const MeshLibrary::Part& p) { return p.name == "Inside M_RedBrick_01"; }));
            // (What broken brick shows, though the wall itself has no texture coordinates.)
            GIANT_CHECK(before != nullptr && before->has_uvs && std::any_of(before->parts.begin(), before->parts.end(), [](const MeshLibrary::Part& p) {
                return p.material && p.material->maps.base_color == "@image/broken_brick" && p.material->maps.normal == "@image/broken_brick_normal" && p.material->metallic == 0.0f;
            }));
        }
        GIANT_CHECK(f.run("create_entities", {{"entities", {{{"kit", "wall"}}}}}).ok);
    }
    // Overridden: another way of breaking and fewer pieces; or not cut at all.
    const auto shards = f.run("create_kit", {{"name", "pane"}, {"from_file", file}, {"breakable", true}, {"break_style", "shards"},
                                             {"cut_pieces", 6}, {"cut_under", 0}, {"cut_seed", 9}});
    GIANT_CHECK(shards.ok && shards.value["cut"]["break_style"] == "shards" && shards.value["levels"][1] == 0 &&
                shards.value["levels"][0].get<u32>() <= 6);
    const auto whole = f.run("create_kit", {{"name", "uncut"}, {"from_file", file}, {"breakable", true}, {"cut", false}});
    GIANT_CHECK(whole.ok && whole.value["pieces"] == 1 && !whole.value.contains("cut"));
    // Not breakable: not cut, as before.
    const auto still = f.run("create_kit", {{"name", "still"}, {"from_file", file}});
    GIANT_CHECK(still.ok && still.value["pieces"] == 1);
    // Made again as they were: the shards as shards, the uncut one in one piece.
    const auto shards_again = f.run("create_kit", {{"name", "pane"}, {"from_file", file}, {"replace", true}});
    GIANT_CHECK(shards_again.ok && shards_again.value["cut"] == shards.value["cut"] && shards_again.value["levels"] == shards.value["levels"]);
    const auto whole_again = f.run("create_kit", {{"name", "uncut"}, {"from_file", file}, {"replace", true}});
    GIANT_CHECK(whole_again.ok && whole_again.value["pieces"] == 1 && f.state.scene.find_kit("uncut")->breakable);
    // Said to be of something else: it breaks that way, and every piece is of it.
    const auto wooden = f.run("create_kit", {{"name", "wooden"}, {"from_file", file}, {"breakable", true}, {"surface", "wood"}});
    GIANT_CHECK(wooden.ok && wooden.value["cut"]["break_style"] == "grain" && wooden.value["cut"]["made_of"] == "wood");
    for (const world::KitPiece& p : f.state.scene.find_kit("wooden")->pieces) GIANT_CHECK(p.material.surface == world::Surface::wood);
    // What cannot be cut (a flat sheet) is made in one piece when cutting is only the default, with
    // why; asked for, it is refused.
    std::string flat = wall;
    flat.replace(flat.find("\"scale\":[4,3,0.3]"), 17, "\"scale\":[4,3,0.0]");
    std::ofstream(dir / "flat.gltf") << flat;
    const std::string sheet = MeshLibrary::normalize((dir / "flat.gltf").string());
    const auto uncuttable = f.run("create_kit", {{"name", "sheet"}, {"from_file", sheet}, {"breakable", true}});
    GIANT_CHECK(uncuttable.ok && uncuttable.value["pieces"] == 1 && uncuttable.value["problems"].size() == 1);
    GIANT_CHECK(!f.run("create_kit", {{"name", "sheet2"}, {"from_file", sheet}, {"breakable", true}, {"cut", true}}).ok);
    // A folder with a # in its name.
    fs::create_directories(dir / "Pack #2");
    std::ofstream(dir / "Pack #2" / "wall.gltf") << wall;
    const auto hashed = f.run("create_kit", {{"name", "hashed"}, {"from_file", (dir / "Pack #2" / "wall.gltf").string()}, {"breakable", true}});
    GIANT_CHECK(hashed.ok && hashed.value.contains("cut"));
    // Saved and loaded in another editor: every piece draws. Exported anew twice as wide between:
    // the kit is cut again, its pieces where the new ones are.
    const std::string saved = (dir / "town.scene.json").string();
    GIANT_CHECK(f.run("save_scene", {{"path", saved}}).ok);
    {
        MeshLibrary::forget_cuts();
        Fixture other;
        const auto loaded = other.run("load_scene", {{"path", saved}});
        GIANT_CHECK(loaded.ok && !loaded.value.contains("mesh_errors") && !loaded.value.contains("kits_cut_again"));
        GIANT_CHECK(other.state.scene.find_kit("wall") != nullptr && *other.state.scene.find_kit("wall") == *f.state.scene.find_kit("wall"));
    }
    std::string wider = wall;
    wider.replace(wider.find("\"scale\":[4,3,0.3]"), 17, "\"scale\":[8,3,0.3]");
    std::ofstream(dir / "wall.gltf") << wider;
    {
        MeshLibrary::forget_cuts();
        Fixture other;
        const auto loaded = other.run("load_scene", {{"path", saved}});
        GIANT_CHECK(loaded.ok && !loaded.value.contains("mesh_errors") && loaded.value.contains("kits_cut_again"));
        const world::Kit* kit = other.state.scene.find_kit("wall");
        double reach = 0.0;
        for (const world::KitPiece& p : kit->pieces) reach = std::max(reach, std::abs(p.transform.position.x));
        GIANT_CHECK(reach > 2.5 && kit->breakable);
        for (const world::KitPiece& p : other.state.scene.find_kit("wooden")->pieces) GIANT_CHECK(p.material.surface == world::Surface::wood);
        // A piece of the old cut is not made of the new file: said, never drawn in the old one's place.
        MeshLibrary fresh(nullptr);
        const MeshLibrary::Loaded old = fresh.load(f.state.scene.find_kit("wall")->pieces[5].mesh);
        GIANT_CHECK(old.mesh == nullptr && old.error.find("has changed") != std::string::npos);
    }
    // In the same editor, the file exported anew: the uncut look is read again too, so the wall is
    // as wide before it breaks as after; what fell off the old cut is not taken from the new one.
    {
        Fixture same;
        std::ofstream(dir / "wall.gltf") << wall;
        GIANT_CHECK(same.run("create_kit", {{"name", "wall"}, {"from_file", file}, {"breakable", true}}).ok);
        const auto wide = [&](const char* kit) {
            const MeshLibrary::Mesh* m = same.meshes.find(same.state.scene.find_kit(kit)->pieces[0].mesh);
            return m != nullptr ? m->box_max.x - m->box_min.x : 0.0f;
        };
        GIANT_CHECK(std::abs(wide("wall") - 4.0f) < 0.01f);
        const std::string path = (dir / "same.scene.json").string();
        GIANT_CHECK(same.run("create_entity", {{"kit", "wall"}, {"position", {0, 0, 0}}}).ok);
        const world::EntityId id = same.state.scene.entities().front().id;
        world::CellDamage damage;
        world::KeptKit fallen;
        fallen.entity = id;
        fallen.kit = "wall";
        fallen.cut = world::kit_cut(*same.state.scene.kit_of(*same.state.scene.find(id)));
        fallen.pieces.push_back({5, {1.0, 0.0, 1.0}, {}, {1.0f, 1.0f, 1.0f}});
        damage.kits.push_back(fallen);
        same.state.scene.set_damage(world::cell_of({}), damage);
        GIANT_CHECK(fallen.cut != 0 && same.state.scene.kept_kit(id) != nullptr);
        GIANT_CHECK(same.run("save_scene", {{"path", path}}).ok);
        GIANT_CHECK(same.run("load_scene", {{"path", path}}).ok && same.state.scene.kept_kit(id) != nullptr);
        std::ofstream(dir / "wall.gltf") << wider;
        const auto loaded = same.run("load_scene", {{"path", path}});
        GIANT_CHECK(loaded.ok && loaded.value.contains("kits_cut_again") && std::abs(wide("wall") - 8.0f) < 0.01f);
        GIANT_CHECK(same.state.scene.kept_kit(id) == nullptr);
        // Its look alone changed: the pieces take it with the whole.
        std::string blue = wider;
        const usize name_at = blue.find("M_RedBrick_01");
        blue.replace(name_at, 13, "M_OakPlanks_1");
        std::ofstream(dir / "wall.gltf") << blue;
        GIANT_CHECK(same.run("create_kit", {{"name", "wall"}, {"from_file", file}, {"replace", true}}).ok);
        for (const world::KitPiece& p : same.state.scene.find_kit("wall")->pieces) GIANT_CHECK(p.material.surface == world::Surface::wood);
        // What a person said it is made of stays.
        GIANT_CHECK(same.run("create_kit", {{"name", "said"}, {"from_file", file}, {"breakable", true}, {"surface", "stone"}}).ok);
        const auto said = same.run("create_kit", {{"name", "said"}, {"from_file", file}, {"replace", true}});
        GIANT_CHECK(said.ok && said.value["cut"]["made_of"] == "stone");
        for (const world::KitPiece& p : same.state.scene.find_kit("said")->pieces) GIANT_CHECK(p.material.surface == world::Surface::stone);
        // Cut but not to break: made again, still so. A kit of shapes replaced by a file breaks as a new one would.
        GIANT_CHECK(same.run("create_kit", {{"name", "still"}, {"from_file", file}, {"cut", true}, {"breakable", false}}).ok);
        const auto still_cut = same.run("create_kit", {{"name", "still"}, {"from_file", file}, {"replace", true}});
        GIANT_CHECK(still_cut.ok && still_cut.value.contains("cut") && !same.state.scene.find_kit("still")->breakable);
        GIANT_CHECK(same.run("create_kit", {{"name", "cubes"}, {"pieces", Json::array({{{"shape", "cube"}}})}, {"breakable", true}}).ok);
        const auto cubes = same.run("create_kit", {{"name", "cubes"}, {"from_file", file}, {"replace", true}, {"breakable", true}});
        GIANT_CHECK(cubes.ok && cubes.value.contains("cut"));
        // Refused, the file mended, asked again: cut as it is now.
        std::ofstream(dir / "mend.gltf") << flat;
        const Json mend = {{"name", "mend"}, {"from_file", (dir / "mend.gltf").string()}, {"cut", true}, {"breakable", true}};
        GIANT_CHECK(!same.run("create_kit", mend).ok);
        std::ofstream(dir / "mend.gltf") << wall;
        GIANT_CHECK(same.run("create_kit", mend).ok);
        // One kit cut again and one that cannot be: said of both.
        GIANT_CHECK(same.run("save_scene", {{"path", path}}).ok);
        std::ofstream(dir / "wall.gltf") << wall;
        std::ofstream(dir / "mend.gltf") << flat;
        const auto mixed = same.run("load_scene", {{"path", path}});
        GIANT_CHECK(mixed.ok && mixed.value["kits_cut_again"].size() == 4 && mixed.value["kits_not_cut_again"].size() == 1);
        std::ofstream(dir / "wall.gltf") << wider;
    }
    // Kept on disk: the next editor reads the cut back, the same to the last byte; a file spoiled
    // or cut short is not trusted, and the cut is made again.
    {
        const fs::path keep = dir / "kept";
        MeshLibrary::CutAsk ask;
        ask.file = file;
        ask.style = geometry::BreakStyle::courses;
        ask.pieces = 8;
        ask.under = 3;
        std::string why;
        const auto same = [](const MeshLibrary::CutMade& a, const MeshLibrary::CutMade& b) {
            if (a.pieces.size() != b.pieces.size() || a.open_pieces != b.open_pieces) return false;
            for (usize i = 0; i < a.pieces.size(); ++i) {
                const MeshLibrary::CutMade::Piece& p = a.pieces[i];
                const MeshLibrary::CutMade::Piece& q = b.pieces[i];
                if (p.parent != q.parent || p.level != q.level || !(p.middle == q.middle) || p.hull != q.hull || p.hull_parts != q.hull_parts ||
                    p.material != q.material || p.parts.size() != q.parts.size() || ClusterCache::pack(p.clusters) != ClusterCache::pack(q.clusters)) {
                    return false;
                }
                for (usize k = 0; k < p.parts.size(); ++k) {
                    if (p.parts[k].material != q.parts[k].material || p.parts[k].triangles != q.parts[k].triangles ||
                        ClusterCache::pack(p.parts[k].clusters) != ClusterCache::pack(q.parts[k].clusters)) {
                        return false;
                    }
                }
            }
            return true;
        };
        const auto cut_now = [&] {
            MeshLibrary::forget_cuts();
            MeshLibrary library(nullptr, keep);
            return library.cut(ask, false, why);
        };
        const auto first = cut_now();
        GIANT_CHECK(first != nullptr && first->pieces.size() > 8);
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(keep)) files.push_back(entry.path());
        GIANT_CHECK(files.size() == 1);
        std::string bytes;
        {
            std::ifstream in(files[0], std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        const auto written = fs::file_size(files[0]);
        GIANT_CHECK(written == bytes.size());
        const auto again = cut_now();
        GIANT_CHECK(again != nullptr && first != again && same(*first, *again));
        for (usize k = 0; k < 40; ++k) {
            std::string spoiled = bytes;
            if (k % 2 == 0) {
                spoiled.resize(bytes.size() * k / 40);
            } else {
                for (usize at = k * 7 % 64; at < spoiled.size(); at += 97 * k) spoiled[at] = static_cast<char>(spoiled[at] ^ 0x55);
            }
            std::ofstream(files[0], std::ios::binary | std::ios::trunc) << spoiled;
            const auto cut_anew = cut_now();
            GIANT_CHECK(cut_anew != nullptr && same(*first, *cut_anew));
        }
        MeshLibrary::forget_cuts();
    }
    // Refused.
    GIANT_CHECK(!f.run("create_kit", {{"name", "x"}, {"pieces", {{{"shape", "cube"}}}}, {"cut", true}}).ok);
    GIANT_CHECK(!f.run("create_kit", {{"name", "x"}, {"from_file", file}, {"cut", false}, {"cut_pieces", 4}}).ok);
    GIANT_CHECK(!f.run("create_kit", {{"name", "x"}, {"from_file", file}, {"breakable", true}, {"cut_under", 1}}).ok);
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

GIANT_TEST("kits: what a thing is said to be made of is what shows inside it; what is not known has no surface of its own there") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_inside_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const auto file = [&](const char* name, const char* look) {
        std::string text(geometry::testing::k_breakable_house);
        text = text.substr(0, text.find("\"nodes\":[{")) + R"("nodes":[{"name":"Wall","mesh":0,"translation":[0,1.5,0],"scale":[4,3,2]}],"scenes":[{"nodes":[0]}],"scene":0})";
        const usize looks = text.find("\"materials\":["), end = text.find(']', looks);
        text = text.substr(0, looks) + "\"materials\":[" + look + ",{\"name\":\"Unused\"}]" + text.substr(end + 1);
        std::ofstream(dir / name) << text;
        return MeshLibrary::normalize((dir / name).string());
    };
    Fixture f;
    // The image on the cut faces of a kit made of the file (one for all its pieces), "" with none; and every piece's surface.
    const auto inside = [&](const std::string& path, const char* surface, world::Surface pieces) {
        Json args = {{"name", "it"}, {"from_file", path}, {"breakable", true}, {"replace", f.state.scene.find_kit("it") != nullptr}};
        if (surface[0] != 0) args["surface"] = surface;
        const auto made = f.run("create_kit", args);
        GIANT_CHECK(made.ok);
        std::set<std::string> shown;
        if (!made.ok) return std::string("?");
        for (const world::KitPiece& p : f.state.scene.find_kit("it")->pieces) {
            GIANT_CHECK(p.material.surface == pieces);
            if (p.whole) continue;
            const MeshLibrary::Mesh* m = f.state.meshes->find(p.mesh);
            GIANT_CHECK(m != nullptr);
            if (m == nullptr) continue;
            // (Its outside's look is its own, however little of it there is.)
            if (!m->parts.empty()) GIANT_CHECK(!m->parts.front().name.starts_with("Inside "));
            for (const MeshLibrary::Part& part : m->parts) {
                if (part.name.starts_with("Inside ") && part.material) shown.insert(part.material->maps.base_color);
            }
        }
        GIANT_CHECK(shown.size() == 1);
        return shown.empty() ? std::string("?") : *shown.begin();
    };
    using world::Surface;
    const std::string plain = file("plain.gltf", R"({"name":"Material_01"})"), brick = file("brick.gltf", R"({"name":"M_Brick"})");
    GIANT_CHECK(inside(plain, "", Surface::standard) == "@image/broken_plaster");
    GIANT_CHECK(inside(plain, "concrete", Surface::concrete) == "@image/broken_concrete" && inside(plain, "stone", Surface::stone) == "@image/broken_stone");
    GIANT_CHECK(inside(brick, "wood", Surface::wood) == "@image/broken_wood_across" && inside(brick, "metal", Surface::metal).empty());
    // Its name says so, for a scene that loads it in another editor.
    const std::string path = f.state.scene.find_kit("it")->pieces[1].mesh;
    GIANT_CHECK(path.find("+metal/") != std::string::npos && MeshLibrary::cut_ask(path)->made_of == Surface::metal);
    std::string wrong = path;
    wrong.replace(wrong.find("+metal"), 6, "+jelly");
    GIANT_CHECK(f.state.meshes->load(wrong).mesh == nullptr);
    std::error_code gone;
    fs::remove_all(dir, gone);
}
