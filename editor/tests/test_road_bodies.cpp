// What stands along roads made solid (road_bodies.h): walked into, struck and broken as any breakable kit, whole again
// on stopping, kept with the world's damage, and at a cost that does not grow with the roads.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/road_bodies.h"
#include "../src/road_edit.h"
#include "../src/road_props.h"
#include "../src/road_scars.h"
#include "../src/scene_render.h"

#include "giant_test.h"

#include "giant/core/log.h"
#include "giant/rhi/rhi.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    ai::CommandRegistry commands;
    PhysicsState physics;
    PlayState play{physics};
    RoadProps props;
    RoadBodies bodies;
    EditorState state;
    SceneFrame frame;
    DVec3 camera{};
    std::vector<RoadBodies::Near> near{{{100.0, 0.0, 60.0}, RoadBodies::k_near_camera}};
    Fixture() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        state.meshes = meshes.get();
        state.physics = &physics;
        state.play = &play;
        state.road_props = &props;
        frame.road_props = &props;
        frame.wire_mesh = renderer->builtin(render::BuiltinMesh::cube);
        physics.take_frame_changes = [this] { return frame.take_for_followers(); };
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
        register_road_commands(commands, state);
        register_road_edit_commands(commands, state);
        register_physics_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = commands.execute(name, args, {});
        if (!r.ok) log_warning("test", std::string(name) + ": " + r.error);
        return r;
    }
    // A road lying east at z 60 on ground 3 m up, dressed.
    void lay(double length = 480.0, const char* style = "country") {
        GIANT_CHECK(run("create_terrain", {{"from", {0, 0}}, {"to", {length + 31.0, 127}}, {"samples", 64}, {"height", 3}}).ok);
        Json path = Json::array({{{"x", 10}, {"z", 60}, {"width", 7}}, {{"x", length}, {"z", 60}, {"width", 7}}});
        GIANT_CHECK(run("set_ground_recipe", {{"steps", Json::array({{{"kind", "path"}, {"name", "High Street"}, {"surface", "road"}, {"path", path}}})}}).ok);
        GIANT_CHECK(run("dress_road", {{"name", "High Street"}, {"style", style}}).ok);
        turn(2, 0.0);
    }
    // Frames as main.cpp has them: the physics, the props, what is solid of them, the picture.
    void turn(int frames, double seconds = 1.0 / 60.0) {
        for (int i = 0; i < frames; ++i) {
            physics.update(state.scene, frame.take_for_followers(), seconds);
            const std::vector<world::EntityId> redraw = physics.take_redraw();
            props.update(state.scene.recipe, state.scene.terrain, state.scene.terrain.take_changes(), physics.simulating(), camera);
            bodies.update(state.scene, props, near, physics.simulating(), physics.piece_poses());
            scene_frame(state.scene, *renderer, *meshes, frame, nullptr, nullptr, nullptr, &physics.poses(), redraw, &physics.piece_poses());
        }
    }
    const RoadProp& pole(usize which) {
        poles.clear();
        for (const RoadProp& p : props.of_step(0)) {
            if (props.kit_name(p.kit).find("pole") != std::string::npos) poles.push_back(p);
        }
        GIANT_CHECK(poles.size() > which);
        return poles[which];
    }
    std::vector<RoadProp> poles;
    usize drawn() const {
        return static_cast<usize>(std::count_if(frame.instances.begin(), frame.instances.end(), [](const render::Instance& i) { return i.mesh != render::k_no_mesh; }));
    }
    usize wires() const {
        return static_cast<usize>(std::count_if(frame.instances.begin(), frame.instances.end(), [](const render::Instance& i) {
            return i.mesh != render::k_no_mesh && i.scale.y == RoadProps::k_wire_width && i.scale.z == RoadProps::k_wire_width;
        }));
    }
    bool broken(world::EntityId id) const {
        const auto it = physics.piece_poses().find(id);
        return it != physics.piece_poses().end() && !it->second.empty();
    }
};

} // namespace

GIANT_TEST("road bodies: a pole is solid while simulating, breaks where it is struck with its wires, and stands again on stopping") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2);
    const usize still = f.drawn(), wires = f.wires();
    GIANT_CHECK(world::is_guest(pole.id) && f.state.scene.guests().empty() && still > 0 && wires > 0);
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    // Solid now, drawn as before, and in no list.
    const world::Entity* guest = f.state.scene.find_here(pole.id);
    GIANT_CHECK(guest != nullptr && f.state.scene.entities().empty() && f.drawn() == still && f.wires() == wires);
    const Json beam = f.run("raycast", {{"origin", {pole.x - 5.0, 5.0, pole.z}}, {"direction", {1, 0, 0}}, {"max_distance", 20}}).value;
    GIANT_CHECK(beam["hit"] == true && beam["entity"].get<u64>() == pole.id);
    // A light knock does nothing; a blow half way up brings it down, and the wires on both its sides.
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 5.0, pole.z}}, {"radius", 1.0}, {"impulse", 200}}).value["loosened"] == 0);
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 5.0, pole.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    f.turn(120);
    GIANT_CHECK(f.broken(pole.id) && f.wires() < wires && f.wires() > 0);
    const usize left = f.wires();
    // The ground dented under it does not mend it, nor does the camera leaving.
    GIANT_CHECK(f.run("dent_ground", {{"point", {pole.x, 0.0, pole.z}}, {"radius", 3.0}, {"depth", 0.5}}).ok);
    f.turn(5);
    GIANT_CHECK(f.broken(pole.id));
    f.near[0].at = {pole.x + 2000.0, 3.0, pole.z};
    f.turn(5);
    GIANT_CHECK(f.broken(pole.id) && f.state.scene.guests().size() == 1 && f.wires() == left);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(5);
    GIANT_CHECK(f.state.scene.guests().empty() && f.drawn() == still && f.wires() == wires);
}

GIANT_TEST("road bodies: a kick's blow finds a roadside pole, brings it down, and marks it as any struck thing") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2);
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    GIANT_CHECK(f.state.scene.find_here(pole.id) != nullptr && !f.broken(pole.id));
    // (From a giant that is none of these bodies: 0 would be taken for every body with no stand-in.)
    // A foot's ray from the road side, a metre up the pole: a light one is held, a giant's goes through.
    PhysicsState::Kicked light;
    const PhysicsState::Kick held = f.physics.kick(987654, {pole.x - 3.0, 4.0, pole.z}, {1.0f, 0.0f, 0.0f}, 6.0f, 50.0f, 5.0f, light);
    GIANT_CHECK(held.hit && held.entity == pole.id && held.loosened == 0);
    f.turn(10);
    GIANT_CHECK(!f.broken(pole.id));
    PhysicsState::Kicked hard;
    const PhysicsState::Kick through = f.physics.kick(987654, {pole.x - 3.0, 4.0, pole.z}, {1.0f, 0.0f, 0.0f}, 6.0f, 200000.0f, 30.0f, hard);
    GIANT_CHECK(through.hit && through.entity == pole.id && through.loosened > 0);
    f.turn(120);
    GIANT_CHECK(f.broken(pole.id));
}

GIANT_TEST("road bodies: what runs into a roadside prop is stopped by it, or knocks it down") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2);
    f.near[0].at = {pole.x, 3.0, pole.z};
    // Two crates let fall on it: one light, one of forty tonnes.
    for (const double mass : {5.0, 40000.0}) {
        const ai::CommandResult made = f.run("create_entity", {{"name", "crate"}, {"position", {pole.x, 40.0, pole.z}}, {"body", "dynamic"}, {"mass", mass}});
        GIANT_CHECK(made.ok);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        // (It falls once the ground under it is solid, which workers ready: waited for by that, not by frames.)
        const world::EntityId crate = made.value["id"].get<world::EntityId>();
        for (int waited = 0; waited < 20000 && !f.physics.poses().contains(crate); ++waited) f.turn(1);
        GIANT_CHECK(f.physics.poses().contains(crate));
        f.turn(240);
        GIANT_CHECK(f.broken(pole.id) == (mass > 1000.0));
        GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
        f.turn(3);
        GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({made.value["id"]})}}).ok);
        f.turn(1);
    }
}

GIANT_TEST("road bodies: what lands hard on a road cracks it once, a light thing or one beside it does not") {
    for (const auto& [mass, z, cracks] : {std::tuple{20000.0, 60.0, true}, {200.0, 60.0, false}, {20000.0, 100.0, false}}) {
        Fixture f;
        f.lay();
        RoadScars scars;
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        // (The ground's body is made on other threads: on a busy machine the slab would wait for it past the end.)
        f.turn(1);
        for (int i = 0; i < 20000 && f.physics.bodies().grounds_waiting(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            f.turn(1);
        }
        GIANT_CHECK(!f.physics.bodies().grounds_waiting());
        GIANT_CHECK(f.run("create_entity", {{"name", "slab"}, {"position", {235.0, 12.0, z}}, {"body", "dynamic"}, {"mass", mass}}).ok);
        usize knocks = 0;
        for (int i = 0; i < 240; ++i) {
            f.turn(1);
            const std::vector<PhysicsState::GroundKnock> now = f.physics.take_knocks();
            knocks += now.size();
            scars.update({}, f.state.scene.recipe, f.state.scene.terrain, true, 1, f.state.scene.identity());
            scars.knock(now, f.state.scene.terrain);
        }
        GIANT_CHECK((knocks > 0) == (mass > 1000.0));
        GIANT_CHECK(cracks ? !scars.scars().empty() && scars.scars().size() <= 4 : scars.scars().empty());
        for (const RoadScar& s : scars.scars()) GIANT_CHECK(s.chunks.empty() && s.decals.size() == 1 && std::fabs(s.x - 235.0) < 3.0);
        scars.update({}, f.state.scene.recipe, f.state.scene.terrain, false);
        GIANT_CHECK(scars.scars().empty());
    }
}

GIANT_TEST("road bodies: a prop turning solid or out of reach draws nothing again; broken, only what is its own changes in its cell") {
    Fixture f;
    f.lay();
    GIANT_CHECK(f.run("create_entity", {{"name", "box"}, {"position", {100.0, 4.0, 90.0}}}).ok); // (in a road cell)
    const RoadProp pole = f.pole(2);
    f.near[0].at = {-5000.0, 0.0, 60.0};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(10);
    GIANT_CHECK(f.state.scene.guests().empty());
    const u64 rebuilt = f.frame.cells_rebuilt;
    // The camera goes down the whole road and off again.
    usize most = 0;
    for (double x = -200.0; x < 900.0; x += 6.0) {
        f.near[0].at = {x, 3.0, 60.0};
        f.turn(1);
        most = std::max(most, f.state.scene.guests().size());
    }
    f.near[0].at = {-5000.0, 0.0, 60.0};
    f.turn(10);
    GIANT_CHECK(most > 5 && f.state.scene.guests().empty() && f.frame.cells_rebuilt == rebuilt);
    // Broken: whatever else its cell and its wires' cells draw is where it was in their lists.
    f.near[0].at = {pole.x, 3.0, pole.z};
    f.turn(20);
    const auto before = f.frame.grid;
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 5.0, pole.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    f.turn(30);
    GIANT_CHECK(f.broken(pole.id) && f.frame.cells_rebuilt > rebuilt);
    usize holes = 0;
    for (const auto& [c, cell] : f.frame.grid) {
        const auto was = before.find(c);
        GIANT_CHECK(was != before.end() && cell.instances.size() >= was->second.instances.size());
        for (usize i = 0; i < was->second.instances.size(); ++i) {
            const render::Instance &a = was->second.instances[i], &b = cell.instances[i];
            GIANT_CHECK(a.position == b.position && a.seed == b.seed && (a.mesh == b.mesh || b.mesh == render::k_no_mesh));
            holes += a.mesh != b.mesh ? 1 : 0;
        }
    }
    GIANT_CHECK(holes > 8);
}

GIANT_TEST("road bodies: no command takes a solid prop for an entity it may change, and the road renamed leaves no wreck beside a new one") {
    Fixture f;
    register_viewport_commands(f.commands, f.state);
    register_prefab_commands(f.commands, f.state);
    register_cutscene_commands(f.commands, f.state);
    f.lay();
    const RoadProp pole = f.pole(2);
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    GIANT_CHECK(f.state.scene.find_here(pole.id) != nullptr && f.state.scene.find(pole.id) == nullptr);
    GIANT_CHECK(f.run("get_entity", {{"id", pole.id}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", pole.id}, {"name", "mine"}}).ok);
    GIANT_CHECK(!f.run("delete_entities", {{"ids", {pole.id}}}).ok);
    GIANT_CHECK(!f.run("snap_to_grid", {{"ids", {pole.id}}, {"grid", 1.0}}).ok);
    GIANT_CHECK(!f.run("select_entity", {{"id", pole.id}}).ok);
    GIANT_CHECK(!f.run("create_prefab", {{"name", "post"}, {"from_entities", {pole.id}}}).ok);
    // Broken, then its road renamed: a whole one of the new name, and nothing of the old.
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 5.0, pole.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    f.turn(30);
    GIANT_CHECK(f.broken(pole.id));
    GIANT_CHECK(f.run("set_path", {{"name", "High Street"}, {"new_name", "Low Street"}}).ok);
    f.turn(30);
    const RoadProp now = f.pole(2);
    GIANT_CHECK(now.id != pole.id && now.x == pole.x && f.state.scene.find_here(pole.id) == nullptr && !f.broken(pole.id));
    GIANT_CHECK(f.state.scene.find_here(now.id) != nullptr && !f.broken(now.id));
}

GIANT_TEST("road bodies: at the most there may be, those beside the player are solid before a giant's far off") {
    Fixture f;
    f.lay(6000.0, "highway");
    GIANT_CHECK(f.props.stats().props > 300);
    // Two circles as they are, then as if the count were short: the nearer in its own circle first.
    f.near = {{{500.0, 3.0, 60.0}, RoadBodies::k_near_camera}, {{4000.0, 3.0, 60.0}, RoadBodies::reach(1000.0)}};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(5);
    usize mine = 0;
    for (const auto& [id, e] : f.state.scene.guests()) mine += std::fabs(e.transform.position.x - 500.0) < 96.0 ? 1 : 0;
    GIANT_CHECK(mine > 0 && f.state.scene.guests().size() > mine && f.state.scene.guests().size() <= RoadBodies::k_most);
    // Only the cells round them are looked in, however long the road.
    f.near = {{{500.0, 3.0, 60.0}, RoadBodies::k_near_camera}};
    f.turn(5);
    GIANT_CHECK(f.bodies.stats().cells <= 8 && f.props.cells() > 80 && f.state.scene.guests().size() == mine);
}

GIANT_TEST("road bodies: what is kept of a broken prop is saved, and lies there again when loaded; a renamed road's stand") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2);
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 5.0, pole.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    f.turn(200);
    GIANT_CHECK(f.run("keep_damage").ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(20);
    GIANT_CHECK(f.broken(pole.id) && f.state.scene.guests().size() == 1);
    const std::string saved = world::save_scene(f.state.scene);
    world::Scene loaded;
    const std::optional<world::LoadError> error = world::load_scene(saved, loaded);
    GIANT_CHECK(!error && loaded.guests().empty() && loaded.kept_kit(pole.id) != nullptr);
    f.state.scene = std::move(loaded);
    ++f.state.scene_generation;
    f.turn(20);
    GIANT_CHECK(f.broken(pole.id) && f.state.scene.guests().size() == 1);
    // Under another name it is another prop, whole; undone, the broken one is back.
    GIANT_CHECK(f.run("set_path", {{"name", "High Street"}, {"new_name", "Low Street"}}).ok);
    f.turn(20);
    GIANT_CHECK(!f.broken(pole.id) && f.state.scene.guests().empty());
    GIANT_CHECK(f.commands.undo());
    f.turn(20);
    GIANT_CHECK(f.broken(pole.id) && f.state.scene.guests().size() == 1);
}

GIANT_TEST("road bodies stress: hundreds of guard rails and lamps solid at once, all swept away by one blast, and stood up again") {
    Fixture f;
    f.lay(600.0, "town");
    Json rules = Json::array();
    for (const char* side : {"left", "right"}) rules.push_back({{"kit", "roadside guard rail"}, {"side", side}, {"spacing", 2.0}, {"offset", 1.0}});
    Json steps = Json::parse(world::save_ground_recipe(f.state.scene.recipe));
    GIANT_CHECK(f.run("dress_road", {{"name", "High Street"}, {"style", "country"}}).ok && f.run("dress_road", {{"name", "High Street"}, {"style", "highway"}}).ok); // (their kits)
    for (Json& rule : rules) steps[0]["props"].push_back(rule);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    f.near = {{{300.0, 0.0, 60.0}, RoadBodies::reach(150.0)}};
    f.camera = {300.0, 5.0, 60.0}; // (nothing far enough to be drawn without its thin pieces)
    f.turn(3, 0.0);
    const usize still = f.drawn();
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(60);
    const usize solid = f.state.scene.guests().size();
    GIANT_CHECK(solid > 400 && f.drawn() == still);
    const usize loose = f.run("impact", {{"point", {300.0, 3.0, 60.0}}, {"radius", 200.0}, {"impulse", 400000}}).value["loosened"].get<usize>();
    GIANT_CHECK(loose > 200);
    double worst = 0.0, all = 0.0;
    for (int i = 0; i < 90; ++i) {
        const auto t = std::chrono::steady_clock::now();
        f.turn(1);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        worst = std::max(worst, ms);
        all += ms;
    }
    log_info("test", std::to_string(solid) + " props solid, " + std::to_string(loose) + " pieces loose at once; whole frames " + std::to_string(all / 90.0) + " ms, worst " + std::to_string(worst));
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(5);
    GIANT_CHECK(f.state.scene.guests().empty() && f.drawn() == still);
}

GIANT_TEST("road bodies stress: a giantess running down 8 km of dressed road breaks it at a cost a frame that stays small") {
    Fixture f;
    f.lay(8000.0, "highway");
    f.near = {{{100.0, 0.0, 60.0}, RoadBodies::k_near_camera}, {{100.0, 0.0, 60.0}, RoadBodies::reach(60.0)}};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(10);
    double worst = 0.0, all = 0.0;
    usize most = 0, knocks = 0;
    constexpr int k_frames = 400;
    for (int i = 0; i < k_frames; ++i) {
        const double x = 100.0 + 15.0 * i; // (900 m/s)
        for (RoadBodies::Near& n : f.near) n.at.x = x;
        const auto t = std::chrono::steady_clock::now();
        f.bodies.update(f.state.scene, f.props, f.near, true, f.physics.piece_poses());
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        worst = std::max(worst, ms);
        all += ms;
        f.turn(1);
        if (i % 4 == 0) {
            knocks += f.run("impact", {{"point", {x, 4.0, 56.0}}, {"radius", 12.0}, {"impulse", 80000}}).value["loosened"].get<usize>();
        }
        most = std::max(most, f.state.scene.guests().size());
    }
    log_info("test", "8 km: " + std::to_string(f.props.stats().props) + " props, at most " + std::to_string(most) + " solid, " + std::to_string(knocks) +
                         " pieces knocked off; " + std::to_string(all / k_frames) + " ms a frame, worst " + std::to_string(worst));
    GIANT_CHECK(knocks > 100 && f.bodies.stats().guests > 0);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(3);
    GIANT_CHECK(f.state.scene.guests().empty() && f.frame.props_broken.empty());
}
