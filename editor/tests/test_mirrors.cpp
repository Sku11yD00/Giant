// Mirrors (world::Mirror): set by commands, handed to the renderer as
// reflectors where their entity is drawn (the rectangle scaled and turned
// with it), which draws the mirrored view.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/scene_render.h"

#include "giant_test.h"

#include "gltf_test_files.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    ai::CommandRegistry commands;
    EditorState state;
    SceneFrame frame;
    rhi::TextureHandle target;
    std::unordered_map<world::EntityId, world::Transform> poses; // where moving things are drawn
    std::vector<world::EntityId> moved;
    Fixture() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        rhi::TextureDesc t;
        t.width = 160;
        t.height = 90;
        t.format = rhi::Format::rgba8_srgb;
        t.usage = rhi::TextureUsage::render_target;
        target = device->create_texture(t);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        state.meshes = meshes.get();
        register_scene_commands(commands, state);
    }
    ~Fixture() { meshes.reset(); }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        ai::ExecuteOptions options;
        options.record_history = true;
        return commands.execute(name, args, options);
    }
    world::EntityId create(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // A frame as main runs one, the camera at `eye` looking down -z; the renderer's stats after it.
    const render::RenderStats& frame_step(const DVec3& eye = {0.0, 1.0, 4.0}) {
        scene_frame(state.scene, *renderer, *meshes, frame, nullptr, nullptr, nullptr, &poses, {}, nullptr, nullptr,
                    {}, nullptr, nullptr, moved);
        moved.clear();
        frame.take_for_animation();
        frame.take_for_followers();
        render::FrameInput input;
        input.view.position = eye;
        input.settings = state.render_settings;
        input.instances = frame.instances;
        input.cells = frame.cells;
        input.materials = frame.materials;
        input.reflectors = frame.reflectors;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, input);
        device->end_frame();
        return renderer->last_stats();
    }
};

bool about(const DVec3& a, const DVec3& b, double tolerance = 1e-4) { return length(a - b) < tolerance; }
bool about(const Vec3& a, const Vec3& b, float tolerance = 1e-4f) { return length(a - b) < tolerance; }

} // namespace

GIANT_TEST("mirrors: an entity's mirror is a reflector on its face, scaled and turned with it; off or hidden, none") {
    Fixture f;
    // A slab 2 m wide, 3 m tall and 0.1 m thick, its front face the mirror.
    const world::EntityId glass = f.create({{"shape", "cube"},
                                            {"position", {0.0, 1.5, 0.0}},
                                            {"scale", {2.0, 3.0, 0.1}},
                                            {"metallic", 1.0},
                                            {"roughness", 0.03},
                                            {"mirror", {{"on", true}, {"offset", {0.0, 0.0, 0.5}}}}});
    const auto got = f.run("get_entity", {{"id", glass}});
    GIANT_CHECK(got.ok && got.value["mirror"]["on"] == true && got.value["mirror"]["facing"] == "front");
    GIANT_CHECK(f.frame_step().planar_reflection);
    GIANT_CHECK(f.frame.reflectors.size() == 1);
    if (f.frame.reflectors.size() == 1) {
        const render::Reflector& r = f.frame.reflectors[0];
        GIANT_CHECK(about(r.center, {0.0, 1.5, 0.05}));
        GIANT_CHECK(about(r.across, {1.0f, 0.0f, 0.0f}) && about(r.up, {0.0f, 1.5f, 0.0f}));
    }
    // Half as wide, and turned a quarter turn about y (+x turns to -z, +z to +x).
    GIANT_CHECK(f.run("set_entity", {{"id", glass}, {"rotation", {{"yaw", 90.0}}}, {"mirror", {{"width", 0.5}}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 1);
    if (f.frame.reflectors.size() == 1) {
        const render::Reflector& r = f.frame.reflectors[0];
        GIANT_CHECK(about(r.center, {0.05, 1.5, 0.0}));
        GIANT_CHECK(about(r.across, {0.0f, 0.0f, -0.5f}) && about(r.up, {0.0f, 1.5f, 0.0f}));
    }
    // Seen from the side it faces: drawn; from behind it, or with mirrors off: not.
    GIANT_CHECK(!f.frame_step({4.0, 1.0, -3.0}).planar_reflection); // (looking down -z, the mirror behind)
    GIANT_CHECK(f.run("set_entity", {{"id", glass}, {"rotation", {{"yaw", 0.0}}}}).ok);
    GIANT_CHECK(f.frame_step().planar_reflection);
    GIANT_CHECK(!f.frame_step({0.0, 1.0, -4.0}).planar_reflection);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_reflections", false}}).ok);
    GIANT_CHECK(!f.frame_step().planar_reflection);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_reflections", true}, {"planar_reflection_scale", 0.5}}).ok);
    f.state.scene_stats = f.frame_step();
    GIANT_CHECK(f.state.scene_stats.planar_reflection);
    GIANT_CHECK(f.run("get_render_settings").value["last_frame"]["planar_reflection"] == true);
    // Off: none (its settings kept). Hidden: none.
    GIANT_CHECK(f.run("set_entity", {{"id", glass}, {"mirror", {{"on", false}}}}).ok);
    GIANT_CHECK(!f.frame_step().planar_reflection && f.frame.reflectors.empty());
    GIANT_CHECK(f.run("get_entity", {{"id", glass}}).value["mirror"]["width"] == 0.5);
    GIANT_CHECK(f.run("set_entity", {{"id", glass}, {"mirror", {{"on", true}}}, {"visible", false}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.empty());
    // Undone: shown again, its mirror off as before.
    GIANT_CHECK(f.run("undo").ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.empty() && f.run("get_entity", {{"id", glass}}).value["mirror"]["on"] == false);
    // Out of range values are refused.
    GIANT_CHECK(!f.run("set_entity", {{"id", glass}, {"mirror", {{"width", 0.0}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", glass}, {"mirror", {{"facing", "down"}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", glass}, {"mirror", {{"offset", {0.0, 0.0, 200.0}}}}}).ok);
    GIANT_CHECK(!f.run("set_render_settings", {{"planar_reflection_scale", 0.1}}).ok);
    // How far the image reaches: set and read back, the frame's settings with it.
    GIANT_CHECK(f.run("get_render_settings").value["planar_reflection_far"] == 250.0);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_reflection_far", 40.0}}).ok);
    GIANT_CHECK(f.run("get_render_settings").value["planar_reflection_far"] == 40.0);
    GIANT_CHECK(f.state.render_settings.planar_reflection_far == 40.0f);
    GIANT_CHECK(!f.run("set_render_settings", {{"planar_reflection_far", -1.0}}).ok);
    // Water's own settings.
    GIANT_CHECK(f.run("get_render_settings").value["planar_water"] == true);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_water", false}, {"planar_water_scale", 0.75}, {"planar_water_distance", 80.0}}).ok);
    GIANT_CHECK(!f.state.render_settings.planar_water && f.state.render_settings.planar_water_scale == 0.75f &&
                f.state.render_settings.planar_water_distance == 80.0f);
    GIANT_CHECK(!f.run("set_render_settings", {{"planar_water_scale", 2.0}}).ok);
    GIANT_CHECK(f.run("get_render_settings").value["last_frame"]["planar_water"] == false);
    GIANT_CHECK(f.run("get_render_settings").value["planar_water_scale"] == 0.75 &&
                f.run("get_render_settings").value["planar_water_distance"] == 80.0 &&
                f.run("get_render_settings").value["planar_water_far"] == 500.0);
    GIANT_CHECK(f.run("get_render_settings").value["planar_water_cone"] == false);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_water_cone", true}}).ok && f.state.render_settings.planar_water_cone);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_water_cone", false}}).ok && !f.state.render_settings.planar_water_cone);
    GIANT_CHECK(f.run("get_render_settings").value["quick_reflections"] == true);
    GIANT_CHECK(f.run("set_render_settings", {{"quick_reflections", false}}).ok && !f.state.render_settings.quick_reflections);
    GIANT_CHECK(f.run("get_render_settings").value["quick_reflections"] == false);
    GIANT_CHECK(f.run("set_render_settings", {{"quick_reflections", true}}).ok && f.state.render_settings.quick_reflections);
    // What voxels send back worked out when lit, or at every sample.
    GIANT_CHECK(f.run("get_render_settings").value["stored_reflections"] == true);
    GIANT_CHECK(f.run("set_render_settings", {{"stored_reflections", false}}).ok && !f.state.render_settings.stored_reflections);
    GIANT_CHECK(f.run("get_render_settings").value["stored_reflections"] == false);
    GIANT_CHECK(f.run("set_render_settings", {{"stored_reflections", true}}).ok && f.state.render_settings.stored_reflections);
    GIANT_CHECK(f.run("set_render_settings", {{"planar_water_far", 0.0}}).ok && f.state.render_settings.planar_water_far == 0.0f);
    // A sphere has no flat face: it keeps the setting and carries no mirror.
    const auto ball = f.run("create_entity", {{"shape", "sphere"}, {"mirror", {{"on", true}}}});
    GIANT_CHECK(ball.ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.empty());
}

GIANT_TEST("mirrors: a large flat pane of glass has a reflector a face by itself; a small or thick one, or one told not to, none") {
    Fixture f;
    const world::EntityId pane = f.create({{"shape", "cube"}, {"position", {0.0, 1.5, 0.0}}, {"scale", {3.0, 2.0, 0.02}}, {"glass", true}, {"roughness", 0.02}});
    f.create({{"shape", "cube"}, {"position", {50.0, 1.5, 0.0}}, {"scale", {3.0, 2.0, 0.02}}, {"glass", true}, {"roughness", 0.4}}); // frosted
    f.create({{"shape", "cube"}, {"position", {20.0, 1.5, 0.0}}, {"scale", {0.1, 0.1, 0.01}}, {"glass", true}, {"roughness", 0.02}}); // a small tile
    f.create({{"shape", "cube"}, {"position", {30.0, 1.5, 0.0}}, {"scale", {3.0, 2.0, 0.5}}, {"glass", true}, {"roughness", 0.02}});  // a block
    f.create({{"shape", "cube"}, {"position", {40.0, 1.5, 0.0}}, {"scale", {3.0, 2.0, 0.02}}});                  // not glass
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 2);
    if (f.frame.reflectors.size() == 2) {
        const render::Reflector& front = f.frame.reflectors[0];
        const render::Reflector& back = f.frame.reflectors[1];
        GIANT_CHECK(front.glass && back.glass);
        GIANT_CHECK(about(front.center, {0.0, 1.5, 0.01}) && about(back.center, {0.0, 1.5, -0.01}));
        GIANT_CHECK(about(cross(front.across, front.up), {0.0f, 0.0f, 1.5f}) && about(cross(back.across, back.up), {0.0f, 0.0f, -1.5f}));
    }
    GIANT_CHECK(f.frame_step().planar_reflection); // (the camera before it: the pane shows the image)
    GIANT_CHECK(f.run("set_render_settings", {{"glass_reflections", false}}).ok);
    GIANT_CHECK(!f.frame_step().planar_reflection);
    GIANT_CHECK(f.run("set_render_settings", {{"glass_reflections", true}}).ok);
    // Lying flat (a glass floor): its thin side is y.
    GIANT_CHECK(f.run("set_entity", {{"id", pane}, {"scale", {3.0, 0.02, 2.0}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 2 && about(cross(f.frame.reflectors[0].across, f.frame.reflectors[0].up), {0.0f, 1.5f, 0.0f}));
    // Told not to: none, and the choice is kept.
    GIANT_CHECK(f.run("set_entity", {{"id", pane}, {"mirror", {{"glass", false}}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.empty());
    GIANT_CHECK(f.run("get_entity", {{"id", pane}}).value["mirror"]["glass"] == false);
}

GIANT_TEST("mirrors: a floor's mirror faces up; a mirror that is moved is where it is drawn") {
    Fixture f;
    const world::EntityId floor = f.create({{"shape", "plane"},
                                            {"scale", {10.0, 1.0, 6.0}},
                                            {"roughness", 0.05},
                                            {"mirror", {{"on", true}, {"facing", "up"}}}});
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 1);
    if (f.frame.reflectors.size() == 1) {
        const render::Reflector& r = f.frame.reflectors[0];
        GIANT_CHECK(about(r.center, {0.0, 0.0, 0.0}));
        GIANT_CHECK(about(r.across, {5.0f, 0.0f, 0.0f}) && about(r.up, {0.0f, 0.0f, -3.0f}));
        GIANT_CHECK(about(cross(r.across, r.up), {0.0f, 15.0f, 0.0f})); // reflecting upwards
    }
    GIANT_CHECK(f.frame_step().planar_reflection); // the camera a metre above it
    // Drawn elsewhere (carried, on a lift): its reflector goes with it.
    world::Transform lifted;
    lifted.position = {0.0, 0.5, 0.0};
    lifted.scale = {10.0f, 1.0f, 6.0f};
    f.poses[floor] = lifted;
    f.moved.push_back(floor);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 1 && about(f.frame.reflectors[0].center, {0.0, 0.5, 0.0}));
    // A decal carries none, whatever it says.
    GIANT_CHECK(f.run("set_entity", {{"id", floor}, {"shape", "decal"}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.empty());
}

GIANT_TEST("mirrors: made breakable, one shows its image till it breaks, and its shards keep its look") {
    Fixture f;
    const Json look{{"shape", "cube"}, {"position", {0.0, 1.5, 0.0}}, {"scale", {1.2, 1.8, 0.04}}, {"base_color", {0.9, 0.9, 0.9}}, {"metallic", 1.0}, {"roughness", 0.03}};
    Json hung = look, chrome = look, pane = look;
    hung["mirror"] = {{"on", true}, {"offset", {0.0, 0.0, 0.5}}};
    chrome["position"] = {20.0, 1.5, 0.0};
    pane["position"] = {30.0, 1.5, 0.0};
    pane["surface"] = "glass";
    const world::EntityId mirror = f.create(hung), metal = f.create(chrome), glass = f.create(pane);
    const auto made = f.run("make_breakable", {{"all", true}});
    GIANT_CHECK(made.ok && made.value["made"] == 3 && made.value["problems"].empty());
    GIANT_CHECK(f.state.scene.find(mirror)->kit == "Mirror" && f.state.scene.find(metal)->kit == "Blocks" && f.state.scene.find(glass)->kit == "Mirror");
    const world::Kit* kit = f.state.scene.find_kit("Mirror");
    GIANT_CHECK(kit != nullptr);
    if (kit == nullptr) return;
    // (The pane of that look and size breaks as the mirror does.) Shards, not blocks: many, of the mirror's look, glass, and together the size it was.
    GIANT_CHECK(kit->pieces.size() > 35 && kit->pieces[0].whole && kit->pieces[0].shape == world::Shape::cube);
    Vec3 low{9, 9, 9}, high{-9, -9, -9};
    u32 edged = 0;
    for (const world::KitPiece& p : kit->pieces) {
        GIANT_CHECK(p.material.surface == world::Surface::glass && p.material.metallic == 1.0f && p.material.roughness == 0.03f && p.material.base_color.x == 0.9f);
        if (p.whole) continue;
        const MeshLibrary::Loaded m = f.meshes->load(p.mesh);
        // Its faces the mirror's look; its edges, where it broke, a part of their own of clear glass (a sliver has none).
        GIANT_CHECK(m.mesh != nullptr && (m.mesh->parts.empty() || m.mesh->parts.size() == 2));
        if (m.mesh == nullptr) continue;
        const Vec3 size = m.mesh->box_max - m.mesh->box_min;
        const bool sliver = std::max({size.x, size.y, size.z}) < 0.05f;
        GIANT_CHECK(m.mesh->parts.empty() == sliver);
        edged += m.mesh->parts.empty() ? 0u : 1u;
        if (m.mesh->parts.size() == 2) {
            const MeshLibrary::Part& faces = m.mesh->parts[0];
            const MeshLibrary::Part& edge = m.mesh->parts[1];
            GIANT_CHECK(edge.name == "Inside Glass" && !edge.hidden && edge.triangles > 0 && faces.triangles > 0);
            GIANT_CHECK(edge.material && edge.material->glass && edge.material->metallic == 0.0f && edge.material->two_sided);
        }
        for (const Vec3& q : p.hull) {
            const Vec3 at{static_cast<float>(p.transform.position.x) + q.x * p.transform.scale.x, static_cast<float>(p.transform.position.y) + q.y * p.transform.scale.y,
                          static_cast<float>(p.transform.position.z) + q.z * p.transform.scale.z};
            low = {std::min(low.x, at.x), std::min(low.y, at.y), std::min(low.z, at.z)};
            high = {std::max(high.x, at.x), std::max(high.y, at.y), std::max(high.z, at.z)};
        }
    }
    GIANT_CHECK(about(low, {-0.5f, -0.5f, -0.5f}, 0.01f) && about(high, {0.5f, 0.5f, 0.5f}, 0.01f));
    GIANT_CHECK(edged * 2 > kit->pieces.size()); // (most of a mirror's shards are large enough to show an edge)
    // Whole: its image, where it was. A shard loose: none any more; and none while they fall. Mended: again.
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 1 && about(f.frame.reflectors[0].center, {0.0, 1.5, 0.02}) && about(f.frame.reflectors[0].up, {0.0f, 0.9f, 0.0f}));
    std::unordered_map<world::EntityId, std::vector<sim::PiecePose>> loose;
    const std::vector<world::EntityId> changed{mirror};
    const auto show = [&] {
        scene_frame(f.state.scene, *f.renderer, *f.meshes, f.frame, nullptr, nullptr, nullptr, &f.poses, {}, &loose, nullptr, {}, nullptr, nullptr, changed);
        return f.frame.reflectors.size();
    };
    sim::PiecePose fell;
    fell.piece = 3;
    fell.at = {{0.3, 0.02, 0.5}, {}, {1.0f, 1.0f, 1.0f}};
    loose[mirror] = {fell};
    GIANT_CHECK(show() == 0);
    loose[mirror][0].at.position.y = 0.01;
    GIANT_CHECK(show() == 0);
    loose.clear();
    GIANT_CHECK(show() == 1);
    // A kit with no uncut look: its image goes too, and then its pieces move without the cell made again. One that
    // does not break has no mirror.
    world::Kit& hers = *std::find_if(f.state.scene.kits.begin(), f.state.scene.kits.end(), [](const world::Kit& k) { return k.name == "Mirror"; });
    const world::Kit as_cut = hers;
    hers.pieces.erase(hers.pieces.begin());
    hers.other_cuts = {};
    f.frame = SceneFrame{};
    GIANT_CHECK(show() == 1);
    loose[mirror] = {fell};
    GIANT_CHECK(show() == 0);
    loose[mirror][0].at.position.y = 0.03;
    GIANT_CHECK(show() == 0 && std::any_of(f.frame.grid.begin(), f.frame.grid.end(), [](const auto& c) { return c.second.prev_version != 0; }));
    loose.clear();
    GIANT_CHECK(show() == 1);
    hers.breakable = false;
    f.frame = SceneFrame{};
    GIANT_CHECK(show() == 0);
    hers = as_cut;
    f.frame = SceneFrame{};
    // Kept on disk: read again, not cut again. A box used as a mesh keeps its size. Neither is listed.
    MeshLibrary::forget_cuts();
    std::string why;
    MeshLibrary::CutAsk ask = *MeshLibrary::cut_ask(as_cut.pieces[1].mesh);
    const auto again = f.meshes->cut(ask, false, why);
    GIANT_CHECK(again != nullptr && again->pieces.size() + 1 == as_cut.pieces.size());
    GIANT_CHECK(f.run("list_meshes").value["meshes"].empty());
    const world::EntityId box = f.create({{"mesh", "@box/1200x1800x40"}, {"position", {40.0, 1.0, 0.0}}, {"surface", "glass"}});
    GIANT_CHECK(f.run("make_breakable", {{"ids", {box}}}).ok);
    const world::Kit* boxed = f.state.scene.find_kit(f.state.scene.find(box)->kit);
    GIANT_CHECK(boxed != nullptr && boxed->pieces[0].shape == world::Shape::mesh && boxed->pieces[1].transform.scale.x == 1.0f);
    // Drawn as glass, its surface not said: shards.
    const world::EntityId seen_through = f.create({{"shape", "cube"}, {"position", {50.0, 1.0, 0.0}}, {"scale", {2.0, 2.0, 0.02}}, {"glass", true}});
    GIANT_CHECK(f.run("make_breakable", {{"ids", {seen_through}}}).ok && f.state.scene.find(seen_through)->kit == "Glass");
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.commands.undo() && f.commands.undo());
    // Undone: a cube with its mirror, as it was.
    GIANT_CHECK(f.commands.undo() && f.state.scene.find(mirror)->shape == world::Shape::cube && f.state.scene.find(mirror)->mirror.on);
    // Names of boxes.
    GIANT_CHECK(MeshLibrary::box_path({1.2f, 1.8f, 0.04f}) == "@box/1200x1800x40" && MeshLibrary::box_path({0.0f, 1.0f, 1.0f}) == "@box/1x1000x1000");
    GIANT_CHECK(MeshLibrary::box_size("@box/1200x1800x40").has_value() && MeshLibrary::normalize("@box/1200x1800x40") == "@box/1200x1800x40");
    for (const char* bad : {"@box/", "@box/1x2", "@box/0x1x1", "@box/01x1x1", "@box/1x1x1x1", "@box/1x1x-1", "@box/99999999x1x1", "@box/1.5x1x1"}) {
        GIANT_CHECK(!MeshLibrary::box_size(bad) && f.meshes->load(bad).mesh == nullptr);
    }
}

GIANT_TEST("mirrors: a file's flat pane of polished metal named a mirror is one by itself, as a mesh and as a kit that breaks") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_automirror_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const auto file = [&](const char* name, const char* scale, const char* look) {
        std::string text(geometry::testing::k_breakable_house);
        text = text.substr(0, text.find("\"nodes\":[{")) + R"("nodes":[{"name":"Pane","mesh":0,"translation":[0,1,0.5],"scale":)" + scale +
               R"(}],"scenes":[{"nodes":[0]}],"scene":0})";
        const usize looks = text.find("\"materials\":["), end = text.find(']', looks);
        text = text.substr(0, looks) + "\"materials\":[" + look + ",{\"name\":\"Unused\"}]" + text.substr(end + 1);
        std::ofstream(dir / name) << text;
        return MeshLibrary::normalize((dir / name).string());
    };
    constexpr const char* k_mirror = R"({"name":"M_Mirror","pbrMetallicRoughness":{"baseColorFactor":[0.9,0.9,0.9,1],"metallicFactor":1,"roughnessFactor":0.03}})";
    const std::string wall = file("wall.gltf", "[1.2,1.8,0.04]", k_mirror), floor = file("floor.gltf", "[2,0.04,3]", k_mirror);
    Fixture f;
    const auto mirror = [&](const Json& args) { return f.state.scene.find(f.create(args))->mirror; };
    const world::Mirror hung = mirror({{"mesh", wall}, {"position", {0, 0, 0}}});
    GIANT_CHECK(hung.on && hung.facing == world::MirrorFacing::front && about(hung.offset, {0.0f, 1.0f, 0.52f}) &&
                std::fabs(hung.width - 1.2f) < 1e-4f && std::fabs(hung.height - 1.8f) < 1e-4f);
    GIANT_CHECK(f.frame_step().planar_reflection && f.frame.reflectors.size() == 1);
    const world::Mirror laid = mirror({{"mesh", floor}, {"position", {20, 0, 0}}});
    GIANT_CHECK(laid.on && laid.facing == world::MirrorFacing::up && about(laid.offset, {0.0f, 1.02f, 0.5f}) && std::fabs(laid.height - 3.0f) < 1e-4f);
    // Told otherwise: as told. Too thick, rough, or not said to be a mirror: none.
    GIANT_CHECK(!mirror({{"mesh", wall}, {"mirror", {{"on", false}}}}).on && !mirror({{"mesh", wall}, {"roughness", 0.4}}).on);
    GIANT_CHECK(!mirror({{"mesh", file("block.gltf", "[1,1,1]", k_mirror)}}).on);
    GIANT_CHECK(!mirror({{"mesh", file("steel.gltf", "[1.2,1.8,0.04]", R"({"name":"M_Steel","pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":0.03}})")}}).on);
    GIANT_CHECK(!mirror({{"mesh", file("window.gltf", "[1.2,1.8,0.04]", R"({"name":"M_Window","pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":0.03}})")}}).on);
    // A breakable kit of the file.
    GIANT_CHECK(f.run("create_kit", {{"name", "mirror"}, {"from_file", wall}, {"breakable", true}}).ok);
    const world::Mirror kept = mirror({{"kit", "mirror"}, {"position", {40, 0, 0}}});
    GIANT_CHECK(kept == hung);
    std::error_code gone;
    fs::remove_all(dir, gone);
}

GIANT_TEST("mirrors: the windows of a modular wall and a file's pane of glass mirror by themselves; a placement told not to, none") {
    namespace fs = std::filesystem;
    Fixture f;
    // A wall piece 4 m wide with two windows, placed three times in a row: one flat face of six panes.
    const Json wall{{"shape", "cube"}, {"position", {0.0, 1.5, -0.1}}, {"scale", {4.0, 3.0, 0.2}}};
    const auto window = [](double x) {
        return Json{{"shape", "cube"}, {"position", {x, 1.5, 0.0}}, {"scale", {1.2, 1.6, 0.02}}, {"glass", true}, {"roughness", 0.02}};
    };
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", {wall, window(-1.0), window(1.0)}}}).ok);
    std::vector<world::EntityId> placed;
    for (int n = -1; n <= 1; ++n) placed.push_back(f.create({{"kit", "wall"}, {"position", {4.0 * n, 0.0, 0.0}}}));
    GIANT_CHECK(f.frame_step().planar_reflection);
    GIANT_CHECK(f.frame.reflectors.size() == 12);
    usize front = 0;
    for (const render::Reflector& r : f.frame.reflectors) {
        GIANT_CHECK(r.glass && std::fabs(std::fabs(r.center.z) - 0.01) < 1e-4 && std::fabs(r.center.y - 1.5) < 1e-4);
        const Vec3 out = cross(r.across, r.up);
        if (out.z > 0.0f) ++front;
        GIANT_CHECK((out.z > 0.0f) == (r.center.z > 0.0) && std::fabs(std::fabs(out.z) - 0.6f * 0.8f) < 1e-4f);
    }
    GIANT_CHECK(front == 6);
    // One placement told not to: the other two's.
    GIANT_CHECK(f.run("set_entity", {{"id", placed[0]}, {"mirror", {{"glass", false}}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == 8);
    // Turned a quarter turn and twice the size: its panes with it.
    GIANT_CHECK(f.run("set_entity", {{"id", placed[2]}, {"position", {20.0, 0.0, 0.0}}, {"rotation", {{"yaw", 90.0}}}, {"scale", {2.0, 2.0, 2.0}}}).ok);
    f.frame_step();
    usize turned = 0;
    for (const render::Reflector& r : f.frame.reflectors) {
        if (r.center.x < 15.0) continue;
        ++turned;
        GIANT_CHECK(std::fabs(std::fabs(r.center.x - 20.0) - 0.02) < 1e-4 && std::fabs(r.center.y - 3.0) < 1e-4);
        GIANT_CHECK(std::fabs(std::fabs(cross(r.across, r.up).x) - 1.2f * 1.6f) < 1e-3f);
    }
    GIANT_CHECK(turned == 4);

    // A kit whose pane is too small as made: none, and its two faces once a placement is large enough.
    GIANT_CHECK(f.run("create_kit", {{"name", "hatch"}, {"pieces", {Json{{"shape", "cube"}, {"scale", {0.3, 0.3, 0.01}}, {"glass", true}, {"roughness", 0.02}}}}}).ok);
    const usize small = f.frame.reflectors.size();
    const world::EntityId hatch = f.create({{"kit", "hatch"}, {"position", {40.0, 1.0, 0.0}}});
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == small);
    GIANT_CHECK(f.run("set_entity", {{"id", hatch}, {"scale", {2.0, 2.0, 2.0}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == small + 2);

    // A file's flat pane given a glass look: its box's two faces.
    const fs::path dir = fs::temp_directory_path() / ("giant_autoglass_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    std::string text(geometry::testing::k_breakable_house);
    text = text.substr(0, text.find("\"nodes\":[{")) + R"("nodes":[{"name":"Pane","mesh":0,"translation":[0,1,0.5],"scale":[1.2,1.8,0.04]}],"scenes":[{"nodes":[0]}],"scene":0})";
    std::ofstream(dir / "pane.gltf") << text;
    const std::string pane = MeshLibrary::normalize((dir / "pane.gltf").string());
    const usize before = f.frame.reflectors.size();
    const world::EntityId sheet = f.create({{"mesh", pane}, {"position", {60.0, 0.0, 0.0}}, {"glass", true}, {"roughness", 0.02}});
    f.frame_step();
    const MeshLibrary::Mesh* file = f.state.meshes->find_normalized(pane);
    GIANT_CHECK(file != nullptr);
    if (file != nullptr && file->parts.empty()) {
        GIANT_CHECK(f.frame.reflectors.size() == before + 2);
    } else if (file != nullptr) {
        // (In parts: the first part's look is the entity's, its box the part's own.)
        GIANT_CHECK(file->parts.front().box_min.x <= file->parts.front().box_max.x);
        GIANT_CHECK(f.frame.reflectors.size() >= before);
    }
    GIANT_CHECK(f.run("set_entity", {{"id", sheet}, {"roughness", 0.5}}).ok); // frosted: none
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == before);

    // A file of a wall and its window, the window's look glass by the file's own word: the window
    // part's box alone, the wall's none, the entity's look left alone.
    text = std::string(geometry::testing::k_breakable_house);
    text = text.substr(0, text.find("\"nodes\":[{")) +
           R"("nodes":[{"name":"Wall","mesh":0,"scale":[4,3,0.2]},{"name":"Window","mesh":1,"translation":[0.5,0.25,0],"scale":[1.2,1.6,0.02]}],)"
           R"("scenes":[{"nodes":[0,1]}],"scene":0})";
    const usize looks = text.find("\"materials\":["), end = text.find(']', looks);
    text = text.substr(0, looks) + R"("materials":[{"name":"Brick"},{"name":"Pane","pbrMetallicRoughness":{"roughnessFactor":0.02,"metallicFactor":0},)"
           R"("extensions":{"KHR_materials_transmission":{"transmissionFactor":1}}}])" + text.substr(end + 1);
    std::ofstream(dir / "front.gltf") << text;
    const std::string front_file = MeshLibrary::normalize((dir / "front.gltf").string());
    f.create({{"mesh", front_file}, {"position", {90.0, 0.0, 0.0}}});
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.size() == before + 2);
    for (usize r = before; r < f.frame.reflectors.size(); ++r) {
        const render::Reflector& pane_face = f.frame.reflectors[r];
        GIANT_CHECK(pane_face.glass && std::fabs(pane_face.center.x - 90.5) < 1e-3 && std::fabs(std::fabs(pane_face.center.z) - 0.01) < 1e-4);
        GIANT_CHECK(std::fabs(length(cross(pane_face.across, pane_face.up)) - 0.6f * 0.8f) < 1e-3f);
    }
    std::error_code gone;
    fs::remove_all(dir, gone);
}

GIANT_TEST("glass: a broken piece's cut faces are a pale green, ground edge; its faces and other things stay as they are") {
    world::Material pane;
    pane.glass = true;
    pane.base_color = {1.0f, 1.0f, 1.0f};
    pane.roughness = 0.05f;
    pane.refraction = 0.05f;
    world::Material edge;
    GIANT_CHECK(glass_cut_edge(pane, "Inside Glass_Clear", edge) && edge.glass && edge.roughness == 0.45f && edge.refraction == 0.0f);
    GIANT_CHECK(edge.base_color.y > edge.base_color.z && edge.base_color.z > edge.base_color.x && edge.base_color.x == 0.5f);
    // Frosted already: no smoother. Its faces, and a wall's cut faces: untouched.
    pane.roughness = 0.8f;
    GIANT_CHECK(glass_cut_edge(pane, "Inside", edge) && edge.roughness == 0.8f);
    world::Material kept = edge;
    GIANT_CHECK(!glass_cut_edge(pane, "Glass_Clear", edge) && edge.roughness == kept.roughness);
    pane.glass = false;
    GIANT_CHECK(!glass_cut_edge(pane, "Inside M_RedBrick_01", edge));
}

GIANT_TEST("glass: its metallic reaches the renderer as its coating, and a coated pane is a material of its own") {
    Fixture f;
    const Json pane{{"shape", "cube"}, {"scale", {1.2, 1.2, 0.008}}, {"glass", true}, {"roughness", 0.03}};
    Json coated = pane;
    coated["position"] = {3.0, 0.0, 0.0};
    coated["metallic"] = 0.3;
    f.create(pane);
    f.create(coated);
    f.frame_step();
    u32 bare = 0, with = 0;
    for (usize m = 0; m < f.frame.materials.size(); ++m) {
        const render::Material& r = f.frame.materials[m];
        if (!r.glass || f.frame.users[m] == 0) continue;
        bare += r.metallic == 0.0f ? 1u : 0u;
        with += r.metallic == 0.3f ? 1u : 0u;
    }
    GIANT_CHECK(bare == 1 && with == 1);
}
