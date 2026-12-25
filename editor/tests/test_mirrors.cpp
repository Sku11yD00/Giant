// Mirrors (world::Mirror): set by commands, handed to the renderer as
// reflectors where their entity is drawn (the rectangle scaled and turned
// with it), which draws the mirrored view.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/scene_render.h"

#include "giant_test.h"

#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <cmath>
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
    GIANT_CHECK(f.run("set_render_settings", {{"planar_water_far", 0.0}}).ok && f.state.render_settings.planar_water_far == 0.0f);
    // A sphere has no flat face: it keeps the setting and carries no mirror.
    const auto ball = f.run("create_entity", {{"shape", "sphere"}, {"mirror", {{"on", true}}}});
    GIANT_CHECK(ball.ok);
    f.frame_step();
    GIANT_CHECK(f.frame.reflectors.empty());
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
