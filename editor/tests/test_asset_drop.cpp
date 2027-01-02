// Dragging assets from the Assets panel into the viewport (editor UI plan,
// piece 5): where a drop lands (drop_point), what each kind does there
// (AssetType::drop), which map a texture paints (texture_map_for), and the
// window point a world point falls on (project_to_window, camera_ray's inverse).
#include "../src/asset_index.h"
#include "../src/editor_commands.h"
#include "../src/editor_layout.h"
#include "../src/viewport_pick.h"

#include <string>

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
    const auto map = [](const char* name) { return std::string(texture_map_for(name).map); };
    // Colour: named so, or nothing known (a plain picture, even of metal).
    GIANT_CHECK(map("bark_albedo.png") == "base_color" && map("Bark_BaseColor.png") == "base_color");
    GIANT_CHECK(map("rock.png") == "base_color" && map("brushed_metal.png") == "base_color" && map("rough_stone.jpg") == "base_color");
    GIANT_CHECK(map("rusty_metal_02_diff_4k.jpg") == "base_color"); // Poly Haven: sizes skipped, the last word decides
    GIANT_CHECK(map("rough_block_wall_diff_4k.jpg") == "base_color");
    GIANT_CHECK(map("Wood_Diffuse_Alpha.png") == "base_color"); // a colour map with its alpha
    GIANT_CHECK(map("m_crate.png") == "base_color");
    // Normals, DirectX ones green down (and only those).
    GIANT_CHECK(map("rock_wall_Nrm.tga") == "normal" && !texture_map_for("rock_wall_Nrm.tga").green_down);
    GIANT_CHECK(map("rock_normal_gl_2k.png") == "normal" && !texture_map_for("rock_normal_gl_2k.png").green_down);
    GIANT_CHECK(texture_map_for("rusty_metal_02_nor_dx_4k.jpg").green_down && map("rusty_metal_02_nor_dx_4k.jpg") == "normal");
    GIANT_CHECK(texture_map_for("Rock_NormalDX.png").green_down && texture_map_for("Rock_Normal_DirectX.png").green_down);
    GIANT_CHECK(map("Rock_N.png") == "normal");
    // Packed, single and others.
    GIANT_CHECK(map("rusty_metal_02_arm_4k.jpg") == "roughness_metal" && map("T_Rock_4K_ORM.png") == "roughness_metal");
    GIANT_CHECK(map("Mat_OcclusionRoughnessMetallic.png") == "roughness_metal");
    GIANT_CHECK(map("rock-roughness.jpg") == "roughness" && map("crate_metallic.png") == "metallic" && map("Rock_Metalness_1001.png") == "metallic");
    GIANT_CHECK(map("crate_AO.png") == "occlusion" && map("leaf_opacity.png") == "opacity");
    GIANT_CHECK(map("lamp_Emissive.png") == "emissive" && map("sign_emission_2k.jpg") == "emissive");
    // Maps no material takes.
    for (const char* none : {"rock_disp_4k.png", "rock_Height.png", "Rock_Displacement.exr", "bark_Bump.png", "Gloss.png",
                             "rock_Specular.png", "Mat_MetallicSmoothness.png", "MaskMap.png", "rock_Cavity.png"}) {
        GIANT_CHECK(map(none).empty());
    }
}

GIANT_TEST("asset drop: a model stands where it lands, a texture paints what it lands on, a sound is not dropped") {
    Fixture f;
    const AssetDrop ground{{1.0, 2.0, 3.0}, 0, false, "", "", false, false};
    const AssetUse model = asset_drop(f.type("model"), "assets/oak.glb", ground);
    GIANT_CHECK(model.command == "place_asset" && model.label == "Place here" && model.args["stand"] == true && !model.caution);
    AssetDrop air = ground;
    air.in_air = true;
    const AssetUse in_air = asset_drop(f.type("model"), "assets/oak.glb", air);
    GIANT_CHECK(in_air.command == "place_asset" && in_air.caution && !in_air.args.contains("stand"));
    GIANT_CHECK(model.args["path"] == "assets/oak.glb" && model.args["position"] == Json::array({1.0, 2.0, 3.0}));
    GIANT_CHECK(asset_drop(f.type("model"), "assets/oak.glb", {{0, 0, 0}, 7, false, "Crate", "", false, false}).label == "Place on Crate");

    const AssetUse tree = asset_drop(f.type("assembly"), "trees/maple.assembly", ground);
    GIANT_CHECK(tree.command == "place_asset" && tree.args["path"] == "trees/maple.assembly" && f.types.for_file("Maple.ASSEMBLY").has_value());

    // A texture: nothing on the ground; on a thing, the map its name says, its plain value made 1.
    GIANT_CHECK(asset_drop(f.type("texture"), "t/bark.png", ground).command.empty());
    const AssetUse colour = asset_drop(f.type("texture"), "t/bark_albedo.png", {{0, 0, 0}, 7, false, "Crate", "", false, false});
    GIANT_CHECK(colour.command == "set_entity" && colour.args["id"] == 7);
    GIANT_CHECK(colour.args["maps"]["base_color"] == "t/bark_albedo.png" && colour.args["base_color"] == Json::array({1.0, 1.0, 1.0}));
    const AssetUse rough = asset_drop(f.type("texture"), "t/bark_roughness.png", {{0, 0, 0}, 7, false, "Crate", "", false, false});
    GIANT_CHECK(rough.args["maps"]["roughness"] == "t/bark_roughness.png" && rough.args["roughness"] == 1.0 && !rough.args.contains("base_color"));
    const AssetUse kit = asset_drop(f.type("texture"), "t/bark.png", {{0, 0, 0}, 7, false, "House", "House has pieces with their own looks", false, false});
    GIANT_CHECK(kit.command.empty() && kit.label.find("House") != std::string::npos);

    // A normal map always says which way its green points (a DX one before must not stay); a separate
    // roughness map on a thing with a packed one takes its place; a height map is not painted.
    const AssetUse normal = asset_drop(f.type("texture"), "t/bark_nrm.png", {{0, 0, 0}, 7, false, "Crate", "", false, false});
    GIANT_CHECK(normal.args["maps"]["normal"] == "t/bark_nrm.png" && normal.args["maps"]["normal_green_down"] == false);
    const AssetUse packed = asset_drop(f.type("texture"), "t/bark_roughness.png", {{0, 0, 0}, 7, false, "Crate", "", true, true});
    GIANT_CHECK(packed.args["maps"]["roughness_metal"] == "" && packed.label.find("main part") != std::string::npos);
    GIANT_CHECK(asset_drop(f.type("texture"), "t/bark_height.png", {{0, 0, 0}, 7, false, "Crate", "", false, false}).command.empty());

    // A glow map: what does not glow yet glows at 1, what does keeps its brightness.
    AssetDrop sign{{0, 0, 0}, 7, false, "Sign", "", false, false};
    const AssetUse lit = asset_drop(f.type("texture"), "t/sign_emissive.png", sign);
    GIANT_CHECK(lit.args["maps"]["emissive"] == "t/sign_emissive.png" && lit.args["emissive"] == Json::array({1.0, 1.0, 1.0}));
    sign.glows = true;
    GIANT_CHECK(!asset_drop(f.type("texture"), "t/sign_emissive.png", sign).args.contains("emissive"));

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
    GIANT_CHECK(hit.entity == 0 && hit.in_air && near(hit.point, {500.0, 0.0, 480.0}, 1e-3));
    const Ray up{{500.0, 20.0, 500.0}, {0.0f, 1.0f, 0.0f}};
    GIANT_CHECK(near(drop_point(f.state.scene, nullptr, up).point, {500.0, 30.0, 500.0}, 1e-6) && drop_point(f.state.scene, nullptr, up).in_air);
    // A camera under the ground: the ground is not met where the ray starts.
    const Ray under{{40.0, 1.0, 40.0}, {0.0f, 1.0f, 0.0f}};
    GIANT_CHECK(drop_point(f.state.scene, nullptr, under).in_air);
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
    const AssetUse use = asset_drop(f.type("texture"), file, {{0, 0, 0}, id, false, "Cube", "", false, false});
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
    GIANT_CHECK(layout.add_panel({"Assets", "Scene", "Files", DockSlot::bottom, false, 0, nullptr, nullptr, ""}));
    GIANT_CHECK(layout.show("Assets") && layout.find("Assets")->open);
    GIANT_CHECK(layout.show("Assets")); // asked twice: brought forward once
    const std::vector<std::string> front = layout.take_to_front();
    GIANT_CHECK(front.size() == 1 && front[0] == "Assets");
    GIANT_CHECK(layout.take_to_front().empty());
    GIANT_CHECK(!layout.show("Nothing") && layout.take_to_front().empty());
}

GIANT_TEST("asset drop: what it lands on says whether its look can be painted (people, kits, decals, cloth cannot)") {
    Fixture f;
    world::Entity person;
    person.name = "Ada";
    person.person = 3;
    const world::EntityId pid = f.state.scene.add(person);
    const auto target = [&f](world::EntityId id) { return drop_target(f.state.scene, nullptr, {{0, 0, 0}, id, false}); };
    GIANT_CHECK(target(pid).entity_name == "Ada" && target(pid).unpaintable.find("person") != std::string::npos);
    const ai::CommandResult cube = f.run("create_entity", {{"name", "Box"}});
    const ai::CommandResult decal = f.run("create_entity", {{"shape", "decal"}});
    const ai::CommandResult cloth = f.run("create_entity", {{"shape", "cloth"}});
    GIANT_CHECK(cube.ok && decal.ok && cloth.ok);
    GIANT_CHECK(target(cube.value["id"].get<world::EntityId>()).unpaintable.empty());
    GIANT_CHECK(!target(decal.value["id"].get<world::EntityId>()).unpaintable.empty());
    GIANT_CHECK(!target(cloth.value["id"].get<world::EntityId>()).unpaintable.empty());
    GIANT_CHECK(target(999999).entity == 0); // gone meanwhile: the ground
    // Dropping on the person: refused before set_entity is tried.
    const AssetDrop on = target(pid);
    GIANT_CHECK(asset_drop(f.type("texture"), "t/skin.png", on).command.empty());
}

GIANT_TEST("asset drop: create_entity stand puts its lowest point at the height given, as turned and sized") {
    Fixture f;
    ai::CommandResult r = f.run("create_entity", {{"position", Json::array({0.0, 2.0, 0.0})}, {"scale", Json::array({1.0, 3.0, 1.0})}, {"stand", true}});
    GIANT_CHECK(r.ok && std::fabs(f.state.scene.find(r.value["id"].get<world::EntityId>())->transform.position.y - 3.5) < 1e-5);
    // Turned on its side: its 3 m now lies along x, 1 m tall.
    r = f.run("create_entity", {{"position", Json::array({0.0, 0.0, 0.0})}, {"scale", Json::array({1.0, 3.0, 1.0})},
                                {"rotation", {{"roll", 90.0}}}, {"stand", true}});
    GIANT_CHECK(r.ok && std::fabs(f.state.scene.find(r.value["id"].get<world::EntityId>())->transform.position.y - 0.5) < 1e-4);
    // A plane stays where it is; one undo step takes it away.
    r = f.run("create_entity", {{"shape", "plane"}, {"position", Json::array({0.0, 1.0, 0.0})}, {"stand", true}});
    GIANT_CHECK(r.ok && f.state.scene.find(r.value["id"].get<world::EntityId>())->transform.position.y == 1.0);
    GIANT_CHECK(f.run("undo", Json::object()).ok && f.state.scene.find(r.value["id"].get<world::EntityId>()) == nullptr);
    // stand is create_entity's alone.
    GIANT_CHECK(!f.run("set_entity", {{"id", 1}, {"stand", true}}).ok);
}

GIANT_TEST("asset drop: plan_asset_drop says what a drop would do, changing nothing") {
    Fixture f;
    AssetScanner scanner(f.types);
    f.state.assets = &scanner;
    register_asset_commands(f.commands, f.state);
    const ai::CommandResult made = f.run("create_entity", {{"position", Json::array({32.0, 0.5, 32.0})}});
    GIANT_CHECK(made.ok);
    const usize before = f.state.scene.size();
    ai::CommandResult r = f.run("plan_asset_drop", {{"path", "t/bark_albedo.png"}, {"origin", Json::array({32.0, 20.0, 32.0})},
                                                    {"direction", Json::array({0.0, -1.0, 0.0})}});
    GIANT_CHECK(r.ok && r.value["can"] == true && r.value["type"] == "texture" && r.value["command"] == "set_entity");
    GIANT_CHECK(r.value["entity"] == made.value["id"] && std::fabs(r.value["point"][1].get<double>() - 1.0) < 1e-4);
    r = f.run("plan_asset_drop", {{"path", "s/wind.wav"}, {"origin", Json::array({0.0, 5.0, 0.0})}, {"direction", Json::array({0.0, -1.0, 0.0})}});
    GIANT_CHECK(r.ok && r.value["can"] == false && !r.value.contains("command"));
    GIANT_CHECK(!f.run("plan_asset_drop", {{"path", "x.unknown"}, {"x", 1}, {"y", 1}}).ok);
    GIANT_CHECK(!f.run("plan_asset_drop", {{"path", "a.glb"}, {"x", 1}, {"y", 1}}).ok); // no window here
    GIANT_CHECK(f.state.scene.size() == before);
    // A model planned onto the cube: place_asset standing on its top.
    r = f.run("plan_asset_drop", {{"path", "a.glb"}, {"origin", Json::array({32.0, 20.0, 32.0})}, {"direction", Json::array({0.0, -1.0, 0.0})}});
    GIANT_CHECK(r.ok && r.value["command"] == "place_asset" && r.value["args"]["stand"] == true && r.value["label"] == "Place on cube 1");
    f.state.assets = nullptr;
}
