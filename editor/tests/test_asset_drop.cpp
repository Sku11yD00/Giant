// Dragging assets from the Assets panel into the viewport (editor UI plan,
// piece 5): where a drop lands (drop_point), what each kind does there
// (AssetType::drop), which map a texture paints (texture_map_for), and the
// window point a world point falls on (project_to_window, camera_ray's inverse).
#include "../src/asset_index.h"
#include "../src/editor_commands.h"
#include "../src/editor_layout.h"
#include "../src/viewport_pick.h"

#include "giant_test.h"

#include <cmath>
#include <filesystem>
#include <fstream>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    EditorState state;
    AssetTypes types = default_asset_types();
    Fixture() {
        register_scene_commands(commands, state);
        state.camera.position = {32.0, 20.0, 32.0};
        state.camera.pitch_degrees = -89.0f; // looks down
    }
    ai::CommandResult run(const std::string& name, const Json& args) { return commands.execute(name, args, {}); }
    const AssetType& type(const char* name) { return *types.find(name); }
};

bool near(const DVec3& a, const DVec3& b, double within) {
    return std::fabs(a.x - b.x) < within && std::fabs(a.y - b.y) < within && std::fabs(a.z - b.z) < within;
}

} // namespace

GIANT_TEST("asset drop: a texture's file name says which map it paints") {
    GIANT_CHECK(texture_map_for("bark_albedo.png") == "base_color");
    GIANT_CHECK(texture_map_for("Bark_BaseColor.png") == "base_color");
    GIANT_CHECK(texture_map_for("rock.png") == "base_color");
    GIANT_CHECK(texture_map_for("rock_wall_Nrm.tga") == "normal");
    GIANT_CHECK(texture_map_for("rock_normal_gl.png") == "normal");
    GIANT_CHECK(texture_map_for("Rock_N.png") == "normal");
    GIANT_CHECK(texture_map_for("rock-roughness.jpg") == "roughness");
    GIANT_CHECK(texture_map_for("crate_metallic.png") == "metallic");
    GIANT_CHECK(texture_map_for("crate_AO.png") == "occlusion");
    GIANT_CHECK(texture_map_for("leaf_opacity.png") == "opacity");
    GIANT_CHECK(texture_map_for("metal_plate_albedo.png") == "base_color"); // the last word decides
    GIANT_CHECK(texture_map_for("m_crate.png") == "base_color");            // one letter only as the last word
    GIANT_CHECK(texture_map_for("normal") == "normal");                     // no ending
}

GIANT_TEST("asset drop: a model stands where it lands, a texture paints what it lands on, a sound is not dropped") {
    Fixture f;
    const AssetDrop ground{{1.0, 2.0, 3.0}, 0, "", false};
    const AssetUse model = asset_drop(f.type("model"), "assets/oak.glb", ground);
    GIANT_CHECK(model.command == "create_entity" && model.label == "Place here");
    GIANT_CHECK(model.args["mesh"] == "assets/oak.glb" && model.args["position"] == Json::array({1.0, 2.0, 3.0}));
    GIANT_CHECK(asset_drop(f.type("model"), "assets/oak.glb", {{0, 0, 0}, 7, "Crate", true}).label == "Place on Crate");

    // A texture: nothing on the ground; on a thing, the map its name says, its plain value made 1.
    GIANT_CHECK(asset_drop(f.type("texture"), "t/bark.png", ground).command.empty());
    const AssetUse colour = asset_drop(f.type("texture"), "t/bark_albedo.png", {{0, 0, 0}, 7, "Crate", true});
    GIANT_CHECK(colour.command == "set_entity" && colour.args["id"] == 7);
    GIANT_CHECK(colour.args["maps"]["base_color"] == "t/bark_albedo.png" && colour.args["base_color"] == Json::array({1.0, 1.0, 1.0}));
    const AssetUse rough = asset_drop(f.type("texture"), "t/bark_rough.png", {{0, 0, 0}, 7, "Crate", true});
    GIANT_CHECK(rough.args["maps"]["roughness"] == "t/bark_rough.png" && rough.args["roughness"] == 1.0 && !rough.args.contains("base_color"));
    const AssetUse kit = asset_drop(f.type("texture"), "t/bark.png", {{0, 0, 0}, 7, "House", false});
    GIANT_CHECK(kit.command.empty() && kit.label.find("House") != std::string::npos);

    const AssetUse sound = asset_drop(f.type("sound"), "s/wind.wav", ground);
    GIANT_CHECK(sound.command.empty() && !sound.label.empty());
}

GIANT_TEST("asset drop: it lands on the nearer of the ground and the first thing under the pointer") {
    Fixture f;
    world::Terrain& t = f.state.scene.terrain;
    t.set_samples(16);
    t.set({0, 0}, world::Terrain::Heights(256, 3.0f));
    const Ray down{f.state.camera.position, {0.0f, -1.0f, 0.0f}};
    DropHit hit = drop_point(f.state.scene, nullptr, down);
    GIANT_CHECK(hit.entity == 0 && near(hit.point, {32.0, 3.0, 32.0}, 1e-3));

    // A cube on the ground under it: met first.
    const ai::CommandResult made = f.run("create_entity", {{"position", Json::array({32.0, 3.5, 32.0})}});
    GIANT_CHECK(made.ok);
    hit = drop_point(f.state.scene, nullptr, down);
    GIANT_CHECK(hit.entity == made.value["id"].get<world::EntityId>() && near(hit.point, {32.0, 4.0, 32.0}, 1e-3));
    // A cube under the ground (a cellar): the ground is nearer.
    GIANT_CHECK(f.run("set_entity", {{"id", hit.entity}, {"position", Json::array({32.0, -5.0, 32.0})}}).ok);
    hit = drop_point(f.state.scene, nullptr, down);
    GIANT_CHECK(hit.entity == 0 && near(hit.point, {32.0, 3.0, 32.0}, 1e-3));

    // No ground there: the level y = 0 when looking down to it, else 10 m ahead.
    const Ray away{{500.0, 20.0, 500.0}, normalize_or_zero(Vec3{0.0f, -1.0f, -1.0f})};
    hit = drop_point(f.state.scene, nullptr, away);
    GIANT_CHECK(hit.entity == 0 && near(hit.point, {500.0, 0.0, 480.0}, 1e-3));
    const Ray up{{500.0, 20.0, 500.0}, {0.0f, 1.0f, 0.0f}};
    GIANT_CHECK(near(drop_point(f.state.scene, nullptr, up).point, {500.0, 30.0, 500.0}, 1e-6));
}

GIANT_TEST("asset drop: a world point falls where the ray through that window point goes; none behind") {
    EditorCamera camera;
    camera.position = {100.0, 5.0, -40.0};
    camera.yaw_degrees = 35.0f;
    camera.pitch_degrees = -20.0f;
    for (const float x : {10.0f, 400.0f, 1700.0f}) {
        for (const float y : {30.0f, 500.0f, 1000.0f}) {
            const Vec3 d = camera_ray(camera, x, y, 1920.0f, 1080.0f);
            const DVec3 p{camera.position.x + d.x * 25.0, camera.position.y + d.y * 25.0, camera.position.z + d.z * 25.0};
            const auto w = project_to_window(camera, p, 1920.0f, 1080.0f);
            GIANT_CHECK(w.has_value() && std::fabs(w->x - x) < 0.05f && std::fabs(w->y - y) < 0.05f);
            const DVec3 behind{camera.position.x - d.x * 5.0, camera.position.y - d.y * 5.0, camera.position.z - d.z * 5.0};
            GIANT_CHECK(!project_to_window(camera, behind, 1920.0f, 1080.0f).has_value());
        }
    }
}

GIANT_TEST("asset drop: a dropped texture paints the thing, one undo step") {
    Fixture f;
    const ai::CommandResult made = f.run("create_entity", {{"base_color", Json::array({0.25, 0.5, 0.75})}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    // A file that is there (maps refuse ones that are not), named as a colour map.
    const std::string file = "giant_asset_drop_test_bark_albedo.png";
    { std::ofstream(file, std::ios::binary) << "png"; }
    const AssetUse use = asset_drop(f.type("texture"), file, {{0, 0, 0}, id, "Cube", true});
    const ai::CommandResult painted = f.run(use.command, use.args);
    GIANT_CHECK(painted.ok);
    const world::Entity* e = f.state.scene.find(id);
    GIANT_CHECK(e->material.maps.base_color == file && e->material.base_color.x == 1.0f);
    GIANT_CHECK(f.run("undo", Json::object()).ok);
    e = f.state.scene.find(id);
    GIANT_CHECK(e->material.maps.base_color.empty() && e->material.base_color.x == 0.25f);
    std::filesystem::remove(file);
}

GIANT_TEST("asset drop: a shown panel opens and is asked to the front once (show_panel, show_assets)") {
    EditorLayout layout;
    GIANT_CHECK(layout.add_panel({"Assets", "Scene", "Files", DockSlot::bottom, false, 0, nullptr, nullptr}));
    GIANT_CHECK(layout.show("Assets") && layout.find("Assets")->open);
    GIANT_CHECK(layout.show("Assets")); // asked twice: brought forward once
    const std::vector<std::string> front = layout.take_to_front();
    GIANT_CHECK(front.size() == 1 && front[0] == "Assets");
    GIANT_CHECK(layout.take_to_front().empty());
    GIANT_CHECK(!layout.show("Nothing") && layout.take_to_front().empty());
}
