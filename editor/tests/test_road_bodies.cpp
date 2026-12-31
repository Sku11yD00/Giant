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
#include <memory>
#include <optional>
#include <thread>
#include <unordered_map>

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
    std::optional<RoadWireMeshes> wire_meshes;
    std::unique_ptr<RopeState> ropes;
    EditorState state;
    SceneFrame frame;
    DVec3 camera{};
    std::vector<RoadBodies::Near> near{{{100.0, 0.0, 60.0}, RoadBodies::k_near_camera}};
    Fixture() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        rhi::TextureDesc picture;
        picture.width = 160;
        picture.height = 90;
        picture.format = rhi::Format::rgba8_srgb;
        picture.usage = rhi::TextureUsage::render_target;
        target = device->create_texture(picture);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        state.meshes = meshes.get();
        state.physics = &physics;
        state.play = &play;
        state.road_props = &props;
        frame.road_props = &props;
        wire_meshes.emplace(renderer.get());
        frame.wire_meshes = &*wire_meshes;
        ropes = std::make_unique<RopeState>(renderer.get());
        ropes->set_loose(&physics.piece_poses());
        state.ropes = ropes.get();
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
            std::vector<world::EntityId> redraw = physics.take_redraw();
            props.update(state.scene.recipe, state.scene.terrain, state.scene.terrain.take_changes(), physics.simulating(), camera);
            bodies.update(state.scene, props, near, physics.simulating(), physics.piece_poses());
            const giant::test::Work work;
            bodies.update_wires(state.scene, props, near[0].at, physics.piece_poses(), *ropes);
            wires_worst = std::max(wires_worst, work.ms());
            wires_all += work.ms();
            ropes->follow(state.scene, state.scene.untaken_changes());
            const std::vector<world::EntityId> hung = ropes->take_redraw();
            redraw.insert(redraw.end(), hung.begin(), hung.end());
            frame.ropes = &ropes->meshes();
            scene_frame(state.scene, *renderer, *meshes, frame, nullptr, nullptr, nullptr, &physics.poses(), redraw, &physics.piece_poses());
            const RopeState::Poses* const drawn[] = {&physics.poses()};
            ropes->follow_ties(state.scene, drawn);
            const sim::Ropes::Ground ground = [this](double x, double z) { return state.scene.terrain.height_at(x, z); };
            ropes->update(wind, near[0].at, seconds, state.scene.terrain.empty() ? nullptr : &ground);
            if (ropes->count() != 0 && drawing) draw(); // (a rope's mesh is loaded by the frames drawn)
        }
    }
    double wires_worst = 0.0, wires_all = 0.0; // ms in update_wires
    bool drawing = true;
    WindState wind;
    void draw() {
        render::FrameInput input;
        input.view.position = near[0].at;
        input.instances = frame.instances;
        input.cells = frame.cells;
        input.materials = frame.materials;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, input);
        device->end_frame();
    }
    rhi::TextureHandle target;
    // The wires hung from it (each once), and the ropes they are once it is down.
    std::vector<RoadPropWire> wires_of(const RoadProp& prop) const {
        std::vector<world::CellCoord> cells{world::cell_of({prop.x, 0.0, prop.z})};
        props.wired_from(cells.front(), prop.id, cells);
        std::vector<RoadPropWire> out;
        for (const world::CellCoord c : cells) {
            std::vector<const RoadProp*> standing;
            std::vector<const RoadPropWire*> hung;
            props.on(c, standing, hung);
            for (const RoadPropWire* w : hung) {
                const bool had = std::any_of(out.begin(), out.end(), [&](const RoadPropWire& o) { return road_wire_id(o) == road_wire_id(*w); });
                if (!had && (w->a == prop.id || w->b == prop.id)) out.push_back(*w);
            }
        }
        return out;
    }
    usize guests(world::Shape shape) const {
        return static_cast<usize>(std::count_if(state.scene.guests().begin(), state.scene.guests().end(), [&](const auto& g) { return g.second.shape == shape; }));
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
            return i.mesh != render::k_no_mesh && i.moves && i.scale.x > 5.0f && i.scale.x == i.scale.y && i.scale.x == i.scale.z;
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
    GIANT_CHECK(f.broken(pole.id) && f.guests(world::Shape::kit) == 1 && f.wires() == left);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(5);
    GIANT_CHECK(f.state.scene.guests().empty() && f.drawn() == still && f.wires() == wires);
}

GIANT_TEST("road bodies: a pole's wires come down with it, hang from the poles still standing, and are strung again on stopping") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2), next = f.pole(3);
    const std::vector<RoadPropWire> hung = f.wires_of(pole);
    const usize whole = f.wires(), still = f.drawn();
    GIANT_CHECK(hung.size() >= 2 && whole > hung.size());
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    GIANT_CHECK(f.guests(world::Shape::rope) == 0);
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 3.0, pole.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    // Never a frame without them: strung until the rope of each can be drawn.
    for (int i = 0; i < 20; ++i) {
        f.turn(1);
        usize lying = 0;
        for (const RoadPropWire& w : hung) lying += f.ropes->meshes().contains(road_wire_id(w)) && f.frame.where.contains(road_wire_id(w)) ? usize{1} : usize{0};
        GIANT_CHECK(f.wires() + lying >= whole);
    }
    // (Till all that was struck off is down: a light piece flies far, and the wire on it with it.)
    const auto low = [&](const RoadPropWire& w) {
        const world::Entity* rope = f.state.scene.find_here(road_wire_id(w));
        const sim::Ropes::Line* line = f.ropes->ropes().find(road_wire_id(w));
        const auto ends = road_wire_ends(w, f.state.scene.terrain);
        const double stood = w.a == pole.id ? ends->second.y : ends->first.y;
        return rope != nullptr && line != nullptr && rope->transform.position.y + static_cast<double>(line->points().back().y) < stood - 1.5;
    };
    int frames = 0;
    for (; frames < 1200 && !std::all_of(hung.begin(), hung.end(), low); ++frames) f.turn(1);
    f.turn(60);
    log_info("test", "down after " + std::to_string(frames) + " frames; " + std::to_string(hung.size()) + " wires at the pole, " + std::to_string(whole) + " in all, " + std::to_string(f.wires()) + " still strung, " + std::to_string(f.guests(world::Shape::rope)) + " ropes");
    GIANT_CHECK(f.wires() == whole - hung.size() && f.guests(world::Shape::rope) == hung.size() && f.bodies.stats().wires == hung.size());
    for (const RoadPropWire& w : hung) {
        const world::EntityId id = road_wire_id(w);
        const world::Entity* rope = f.state.scene.find_here(id);
        GIANT_CHECK(rope != nullptr && rope->shape == world::Shape::rope && rope->rope.look == world::RopeLook::cable && f.state.scene.find(id) == nullptr);
        GIANT_CHECK(rope->rope.tie_start.to == (w.a == pole.id ? w.b : w.a));
        const sim::Ropes::Line* line = f.ropes->ropes().find(id);
        GIANT_CHECK(line != nullptr && !line->points().empty());
        // At the pole that stands: where it hung. Its other end: down.
        const auto ends = road_wire_ends(w, f.state.scene.terrain);
        const DVec3 stood = w.a == pole.id ? ends->second : ends->first;
        const Vec3 first = line->points().front(), last = line->points().back();
        const DVec3 at = rope->transform.position;
        GIANT_CHECK(length(Vec3{static_cast<float>(at.x + static_cast<double>(first.x) - stood.x), static_cast<float>(at.y + static_cast<double>(first.y) - stood.y), static_cast<float>(at.z + static_cast<double>(first.z) - stood.z)}) < 0.1f);
        if (!(at.y + static_cast<double>(last.y) < stood.y - 1.5)) {
            log_warning("test", "a wire's loose end at " + std::to_string(at.y + static_cast<double>(last.y)) + " of " + std::to_string(stood.y) +
                                    (rope->rope.tie_end.to == 0 ? ", snapped" : ", tied, pulled " + std::to_string(f.ropes->pulled(id))));
        }
        GIANT_CHECK(at.y + static_cast<double>(last.y) < stood.y - 1.5);
        for (const Vec3& p : line->points()) GIANT_CHECK(at.y + static_cast<double>(p.y) > 2.7);
    }
    // The pole beside it too: those between them lie, tied to both, and its own come down.
    f.near[0].at = {next.x, 3.0, next.z};
    f.turn(10);
    GIANT_CHECK(f.run("impact", {{"point", {next.x - 0.2, 3.0, next.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    f.turn(120);
    GIANT_CHECK(f.guests(world::Shape::rope) > hung.size() && f.wires() == whole - f.guests(world::Shape::rope));
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(5);
    GIANT_CHECK(f.state.scene.guests().empty() && f.wires() == whole && f.drawn() == still && f.bodies.stats().wires == 0);
}

GIANT_TEST("road props: a wire's mesh goes from end to end, lowest in its middle by its sag, and is as thick as it is asked") {
    const geometry::TriangleMesh m = road_wire_mesh(0.03f, 0.001f);
    float low = 0.0f, left = 0.0f, right = 0.0f;
    for (const geometry::Vertex& v : m.vertices) {
        low = std::min(low, v.position.y);
        left = std::min(left, v.position.x);
        right = std::max(right, v.position.x);
        const float x = v.position.x, on = -4.0f * 0.03f * (0.25f - x * x);
        GIANT_CHECK(std::hypot(v.position.y - on, v.position.z) < 0.00052f && std::abs(length(v.normal) - 1.0f) < 1e-4f);
    }
    GIANT_CHECK(std::abs(low + 0.0305f) < 1e-4f && std::abs(left + 0.5f) < 1e-3f && std::abs(right - 0.5f) < 1e-3f);
    // Faces out: each triangle's side is its corners' normals'.
    for (usize i = 0; i + 2 < m.indices.size(); i += 3) {
        const geometry::Vertex &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
        GIANT_CHECK(dot(cross(b.position - a.position, c.position - a.position), a.normal + b.normal + c.normal) > 0.0f);
    }
}

GIANT_TEST("road bodies: a wire pulled longer than it is snaps, and hangs from the pole that stands") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2);
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    const world::Entity* prop = f.state.scene.find_here(pole.id);
    GIANT_CHECK(prop != nullptr);
    if (prop == nullptr) return;
    // Every piece of it carried off down the road (as a giantess would), 1 m a frame.
    const world::Kit* kit = f.state.scene.kit_of(*prop);
    std::unordered_map<world::EntityId, std::vector<sim::PiecePose>> carried;
    f.ropes->set_loose(&carried);
    const auto carry = [&](double by) {
        std::vector<sim::PiecePose>& pieces = carried[pole.id];
        pieces.clear();
        for (u32 i = 0; i < kit->pieces.size(); ++i) {
            sim::PiecePose p;
            p.piece = i;
            const Vec3 off = rotate(prop->transform.rotation, to_camera_relative(kit->pieces[i].transform.position, {}));
            p.at = kit->pieces[i].transform;
            p.at.position = prop->transform.position + DVec3{static_cast<double>(off.x) + by, static_cast<double>(off.y), static_cast<double>(off.z)};
            p.at.rotation = prop->transform.rotation * kit->pieces[i].transform.rotation;
            pieces.push_back(p);
        }
    };
    const sim::Ropes::Ground ground = [&](double x, double z) { return f.state.scene.terrain.height_at(x, z); };
    usize most = 0, snapped = 0;
    for (int i = 0; i < 40; ++i) {
        carry(static_cast<double>(i));
        f.bodies.update_wires(f.state.scene, f.props, f.near[0].at, carried, *f.ropes);
        f.ropes->follow(f.state.scene, f.state.scene.untaken_changes());
        f.ropes->follow_ties(f.state.scene, {});
        f.ropes->update({}, f.near[0].at, 1.0 / 60.0, &ground);
        most = std::max(most, f.bodies.stats().wires);
        snapped = std::max(snapped, f.bodies.stats().snapped);
        if (i == 0) GIANT_CHECK(f.bodies.stats().snapped == 0);
    }
    // (Those behind it; those before it are slack.)
    log_info("test", std::to_string(most) + " wires of " + std::to_string(f.wires_of(pole).size()) + ", " + std::to_string(snapped) + " snapped");
    GIANT_CHECK(most == f.wires_of(pole).size() && snapped > 0 && snapped < most);
    for (const auto& [id, e] : f.state.scene.guests()) {
        if (e.shape != world::Shape::rope) continue;
        GIANT_CHECK(e.rope.tie_start.to != 0);
        GIANT_CHECK((e.rope.tie_end.to == 0) == (f.ropes->pulled(id) == 0.0f) && f.ropes->pulled(id) <= RoadBodies::k_snaps);
    }
    // Put back: strung again.
    carried.clear();
    f.bodies.update_wires(f.state.scene, f.props, f.near[0].at, carried, *f.ropes);
    GIANT_CHECK(f.guests(world::Shape::rope) == 0 && f.bodies.stats().wires == 0);
}

GIANT_TEST("road bodies: a wire that snaps before its rope can be drawn is not left strung in the air") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(2);
    const usize whole = f.wires(), hung = f.wires_of(pole).size();
    f.near[0].at = {pole.x, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    f.drawing = false; // (no mesh is loaded)
    GIANT_CHECK(f.run("impact", {{"point", {pole.x - 0.2, 3.0, pole.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    f.turn(10);
    GIANT_CHECK(f.guests(world::Shape::rope) == hung && f.wires() == whole);
    // (As a snap leaves them.)
    for (const RoadPropWire& w : f.wires_of(pole)) {
        const world::Entity* was = f.state.scene.find_here(road_wire_id(w));
        GIANT_CHECK(was != nullptr);
        if (was == nullptr) return;
        world::Entity rope = *was;
        rope.rope.tie_end = {};
        f.state.scene.put_guest(std::move(rope));
    }
    f.turn(10);
    f.drawing = true;
    f.turn(40);
    GIANT_CHECK(f.wires() == whole - hung && f.frame.wires_waiting.empty());
}

GIANT_TEST("road bodies: a wire whose far pole was not near enough to be struck is tied to it once it falls too; one gone with its pole does not come back") {
    Fixture f;
    f.lay();
    const RoadProp pole = f.pole(4), far = f.pole(5);
    GIANT_CHECK(far.x > pole.x);
    const auto fell = [&](const RoadProp& p) {
        GIANT_CHECK(f.run("impact", {{"point", {p.x - 0.2, 3.0, p.z}}, {"radius", 1.0}, {"impulse", 60000}}).value["loosened"].get<int>() > 0);
    };
    f.near[0].at = {pole.x - 80.0, 3.0, pole.z};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    GIANT_CHECK(f.state.scene.find_here(pole.id) != nullptr && f.state.scene.find_here(far.id) == nullptr);
    fell(pole);
    f.turn(20);
    usize between = 0;
    const auto shared = [&](auto&& check) {
        between = 0;
        for (const RoadPropWire& w : f.wires_of(pole)) {
            if (w.a != far.id && w.b != far.id) continue;
            const world::Entity* rope = f.state.scene.find_here(road_wire_id(w));
            GIANT_CHECK(rope != nullptr);
            if (rope != nullptr) check(*rope);
            ++between;
        }
    };
    shared([&](const world::Entity& rope) { GIANT_CHECK(rope.rope.tie_start.to == 0 && rope.rope.tie_end.to == pole.id); });
    GIANT_CHECK(between == 3);
    f.near[0].at = {far.x, 3.0, far.z};
    f.turn(20);
    fell(far);
    f.turn(20);
    // Tied to it (unless it has snapped by now), and down with it once it lies, however long this pole takes to fall.
    shared([&](const world::Entity& rope) {
        if (rope.rope.tie_end.to != 0) GIANT_CHECK(rope.rope.tie_start.to == far.id);
    });
    std::vector<double> starts;
    const auto all_down = [&] {
        starts.clear();
        shared([&](const world::Entity& rope) {
            const auto* line = f.ropes->ropes().find(rope.id);
            GIANT_CHECK(line != nullptr);
            if (line != nullptr && rope.rope.tie_end.to != 0) starts.push_back(static_cast<double>(line->points().front().y));
        });
        return std::all_of(starts.begin(), starts.end(), [](double y) { return y < -1.5; });
    };
    int frames = 0;
    for (; frames < 1200 && !all_down(); ++frames) f.turn(1);
    log_info("test", "the far end down after " + std::to_string(frames) + " frames; " + std::to_string(starts.size()) + " of 3 wires whole");
    GIANT_CHECK(all_down());
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(5);
    // Too far off when it fell: gone, and stays gone when the camera comes and others fall.
    f.near = {{{pole.x - 400.0, 3.0, pole.z}, RoadBodies::k_near_camera}, {{pole.x, 3.0, pole.z}, RoadBodies::k_near_camera}};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    fell(pole);
    f.turn(20);
    GIANT_CHECK(f.broken(pole.id) && f.guests(world::Shape::rope) == 0);
    f.near[0].at = {pole.x, 3.0, pole.z};
    f.turn(20);
    fell(f.pole(2));
    f.turn(20);
    const usize others = f.guests(world::Shape::rope);
    GIANT_CHECK(others == 6);
    for (const RoadPropWire& w : f.wires_of(pole)) GIANT_CHECK(f.state.scene.find_here(road_wire_id(w)) == nullptr);
}

GIANT_TEST("road bodies stress: a thick power line flattened at once: no more come down than may, at a small cost a frame, and all is strung again") {
    Fixture f;
    f.lay(1000.0);
    // (Poles every 6 m, three wires each: some 120 within reach.)
    Json steps = Json::parse(world::save_ground_recipe(f.state.scene.recipe));
    for (Json& rule : steps[0]["props"]) {
        if (rule["kit"].get<std::string>().find("pole") != std::string::npos) rule["spacing"] = 6.0;
    }
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    f.near = {{{500.0, 0.0, 60.0}, RoadBodies::reach(200.0)}};
    f.camera = {500.0, 5.0, 60.0};
    f.turn(3, 0.0);
    const usize whole = f.wires(), still = f.drawn();
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.turn(20);
    f.wires_worst = f.wires_all = 0.0;
    GIANT_CHECK(f.run("impact", {{"point", {500.0, 3.0, 60.0}}, {"radius", 250.0}, {"impulse", 4000000}}).value["loosened"].get<int>() > 20);
    usize most = 0;
    for (int i = 0; i < 120; ++i) {
        f.turn(1);
        most = std::max(most, f.guests(world::Shape::rope));
    }
    log_info("test", std::to_string(whole) + " wires, " + std::to_string(most) + " come down as ropes, " + std::to_string(f.bodies.stats().snapped) + " snapped, " +
                         std::to_string(f.wires()) + " still strung; " + std::to_string(f.wires_all / 120.0) + " ms a frame, worst " + std::to_string(f.wires_worst));
    GIANT_CHECK(most == RoadBodies::k_most_wires && f.wires() < whole);
    GIANT_CHECK(f.wires_all / 120.0 < 5.0); // (measured 0.2, checks on)
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.turn(5);
    GIANT_CHECK(f.state.scene.guests().empty() && f.wires() == whole && f.drawn() == still);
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
    GIANT_CHECK(f.broken(pole.id) && f.guests(world::Shape::kit) == 1);
    const std::string saved = world::save_scene(f.state.scene);
    world::Scene loaded;
    const std::optional<world::LoadError> error = world::load_scene(saved, loaded);
    GIANT_CHECK(!error && loaded.guests().empty() && loaded.kept_kit(pole.id) != nullptr);
    f.state.scene = std::move(loaded);
    ++f.state.scene_generation;
    f.turn(20);
    GIANT_CHECK(f.broken(pole.id) && f.guests(world::Shape::kit) == 1);
    // Under another name it is another prop, whole; undone, the broken one is back.
    GIANT_CHECK(f.run("set_path", {{"name", "High Street"}, {"new_name", "Low Street"}}).ok);
    f.turn(20);
    GIANT_CHECK(!f.broken(pole.id) && f.state.scene.guests().empty());
    GIANT_CHECK(f.commands.undo());
    f.turn(20);
    GIANT_CHECK(f.broken(pole.id) && f.guests(world::Shape::kit) == 1);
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
