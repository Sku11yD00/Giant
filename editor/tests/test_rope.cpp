// Rope entities: made from commands, drawn as their own skinned meshes once
// loaded (a rope's tube or a chain's links), remade when their form changes,
// gone when hidden; pushed by command; picked along their hang; never kit
// pieces.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/rope_state.h"
#include "../src/scene_render.h"
#include "../src/swing_state.h"
#include "../src/viewport_pick.h"

#include "giant/core/text_files.h"
#include "giant/sim/hit_shapes.h"
#include "giant_test.h"

#include "giant/geometry/clusters.h"
#include "giant/rhi/rhi.h"
#include "giant/world/prefab.h"
#include "giant/world/scene.h"

#include <cmath>
#include <cstdlib>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

WindState wind(float speed) {
    WindState w;
    w.velocity = {0.0f, 0.0f, speed};
    return w;
}

// The commands over a scene, drawn by a null-device renderer.
struct Fixture {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    std::unique_ptr<RopeState> ropes;
    ai::CommandRegistry commands;
    EditorState state;
    SceneFrame frame;
    rhi::TextureHandle target;
    const RopeState::Poses* moved = nullptr; // where physics has the bodies that move (none: where the scene has them)
    const RopeState::Poses* swung = nullptr; // and where the swings have theirs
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
        ropes = std::make_unique<RopeState>(renderer.get());
        state.meshes = meshes.get();
        state.ropes = ropes.get();
        register_scene_commands(commands, state);
        register_rope_commands(commands, state);
    }
    ~Fixture() {
        ropes.reset(); // meshes leave the renderer first
        meshes.reset();
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        ai::ExecuteOptions options;
        options.record_history = true;
        return commands.execute(name, args, options);
    }
    // A frame as main runs one: the ropes follow, the cells are built, the
    // ropes move on, then the frame is drawn.
    void frame_step(float wind_speed = 0.0f) {
        ropes->follow(state.scene, state.scene.untaken_changes());
        const std::vector<world::EntityId> redraw = ropes->take_redraw();
        frame.ropes = &ropes->meshes();
        scene_frame(state.scene, *renderer, *meshes, frame, nullptr, nullptr, nullptr, nullptr, redraw);
        frame.take_for_followers();
        frame.take_for_animation();
        {
            const RopeState::Poses* const maps[] = {moved, swung};
            ropes->set_movers(state.scene, maps, {0.0, 1.0, 6.0});
        }
        ropes->update(wind(wind_speed), {0.0, 1.0, 6.0}, 1.0 / 60.0);
        render::FrameInput input;
        input.view.position = {0.0, 1.0, 6.0};
        input.instances = frame.instances;
        input.cells = frame.cells;
        input.materials = frame.materials;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, input);
        device->end_frame();
    }
    const render::Instance* drawing(render::MeshId mesh) const {
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == mesh) return &i;
        }
        return nullptr;
    }
};

// Every vertex carried by points of the line with weights that sum to
// 255, every index a vertex, every triangle with some area.
void check_mesh(const geometry::SkinnedTriangleMesh& m, const sim::Ropes::Line& line) {
    GIANT_CHECK(!m.mesh.vertices.empty() && m.mesh.vertices.size() == m.weights.size());
    GIANT_CHECK(!m.mesh.indices.empty() && m.mesh.indices.size() % 3 == 0);
    bool weights_ok = true, finite = true, near_line = true;
    const float reach = line.metres() + 1.0f;
    for (usize v = 0; v < m.weights.size(); ++v) {
        u32 sum = 0;
        for (usize k = 0; k < 4; ++k) {
            sum += m.weights[v].weights[k];
            if (m.weights[v].weights[k] != 0 && m.weights[v].joints[k] >= line.points().size()) weights_ok = false;
        }
        if (sum != 255) weights_ok = false;
        const Vec3 p = m.mesh.vertices[v].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) finite = false;
        if (length(p) > reach) near_line = false;
        const float n = length(m.mesh.vertices[v].normal);
        if (!(n > 0.9f && n < 1.1f)) finite = false;
    }
    GIANT_CHECK(weights_ok);
    GIANT_CHECK(finite);
    GIANT_CHECK(near_line);
    bool indices_ok = true;
    for (const u32 i : m.mesh.indices) {
        if (i >= m.mesh.vertices.size()) indices_ok = false;
    }
    GIANT_CHECK(indices_ok);
    GIANT_CHECK(m.mesh.vertices.size() == rope_vertices(line));
    // Every triangle has some area and faces out: away from the rope's middle line (the x axis) or, at a cut end, along it.
    bool areas = true, outward = true;
    if (indices_ok) {
        for (usize t = 0; t + 2 < m.mesh.indices.size(); t += 3) {
            const Vec3 a = m.mesh.vertices[m.mesh.indices[t]].position, b = m.mesh.vertices[m.mesh.indices[t + 1]].position,
                       c = m.mesh.vertices[m.mesh.indices[t + 2]].position;
            const Vec3 face = cross(b - a, c - a);
            if (!(length(face) > 1e-12f)) areas = false;
            const Vec3 n = m.mesh.vertices[m.mesh.indices[t]].normal + m.mesh.vertices[m.mesh.indices[t + 1]].normal +
                           m.mesh.vertices[m.mesh.indices[t + 2]].normal;
            if (dot(face, n) < 0.0f) outward = false;
        }
    }
    GIANT_CHECK(areas);
    GIANT_CHECK(outward);
    const geometry::SkinnedClusterMesh clusters = geometry::build_skinned_clusters(m);
    GIANT_CHECK(!clusters.mesh.empty());
}

} // namespace

GIANT_TEST("rope: at every level of detail a line drawn bends where its points do: no triangle across a bend that its error does not own to") {
    struct Case {
        world::RopeLook look;
        float thickness, metres;
    };
    // (The second: a power line between two poles. Its coarser levels had triangles 9.6 m long at an error of a millimetre.)
    for (const Case c : {Case{world::RopeLook::cable, 0.03f, 6.0f}, Case{world::RopeLook::cable, 0.03f, 40.0f}, Case{world::RopeLook::rope, 0.05f, 6.0f},
                         Case{world::RopeLook::rope, 0.05f, 40.0f}, Case{world::RopeLook::chain, 0.05f, 6.0f}, Case{world::RopeLook::chain, 0.05f, 40.0f}}) {
        world::RopeSettings s;
        s.look = c.look;
        s.thickness = c.thickness;
        s.end = {c.metres, 0.0f, 0.0f};
        const sim::Ropes::Line line(s, {0.0f, -1.0f, 0.0f});
        const geometry::ClusterMesh m = rope_clusters(line).mesh;
        GIANT_CHECK(!m.empty());
        u32 across = 0;
        for (const geometry::Cluster& k : m.clusters) {
            const float error = k.refined >= 0 ? m.groups[static_cast<usize>(k.refined)].simplified.error : 0.0f;
            for (u32 t = 0; t < k.triangle_count; ++t) {
                const u32* tri = &m.indices[k.first_index + usize{t} * 3];
                const auto [low, high] = std::minmax({m.vertices[tri[0]].position.x, m.vertices[tri[1]].position.x, m.vertices[tri[2]].position.x});
                across += high - low > line.spacing() + 20.0f * error ? 1u : 0u;
            }
        }
        GIANT_CHECK(across == 0);
        // Drawn in full a wire is still cheap: a hundred of them down at once are 150,000 triangles.
        if (c.look == world::RopeLook::cable) GIANT_CHECK(m.source_triangles < 1600);
    }
}

GIANT_TEST("rope: a line's mesh is a tube or links along it, each vertex carried by its points") {
    world::RopeSettings s;
    s.end = {3.0f, 0.0f, 0.0f};
    const sim::Ropes::Line rope(s, {0.0f, -1.0f, 0.0f});
    const geometry::SkinnedTriangleMesh tube = rope_mesh(rope);
    check_mesh(tube, rope);
    s.look = world::RopeLook::chain;
    s.thickness = 0.05f;
    const sim::Ropes::Line chain(s, {0.0f, -1.0f, 0.0f});
    const geometry::SkinnedTriangleMesh links = rope_mesh(chain);
    check_mesh(links, chain);
    GIANT_CHECK(links.mesh.vertices.size() != tube.mesh.vertices.size());
    // (A cable: the slightest of them, for lines seen from far.)
    s.look = world::RopeLook::cable;
    s.thickness = 0.03f;
    const sim::Ropes::Line cable(s, {0.0f, -1.0f, 0.0f});
    const geometry::SkinnedTriangleMesh wire = rope_mesh(cable);
    check_mesh(wire, cable);
    GIANT_CHECK(wire.mesh.vertices.size() < tube.mesh.vertices.size());
    // The longest and thinnest, and the shortest and thickest, stay within the caps.
    s.end = {world::k_max_rope_span, 0.0f, 0.0f};
    s.slack = 3.0f;
    s.thickness = 0.005f;
    for (const world::RopeLook look : {world::RopeLook::rope, world::RopeLook::chain, world::RopeLook::cable}) {
        s.look = look;
        const sim::Ropes::Line longest(s, {0.0f, -1.0f, 0.0f});
        const geometry::SkinnedTriangleMesh m = rope_mesh(longest);
        check_mesh(m, longest);
        GIANT_CHECK(m.mesh.vertices.size() < 40000);
    }
    s.end = {0.05f, 0.0f, 0.0f};
    s.slack = 1.0f;
    s.thickness = 0.5f;
    for (const world::RopeLook look : {world::RopeLook::rope, world::RopeLook::chain, world::RopeLook::cable}) {
        s.look = look;
        const sim::Ropes::Line shortest(s, {0.0f, -1.0f, 0.0f});
        check_mesh(rope_mesh(shortest), shortest);
    }
}

GIANT_TEST("rope: a rope entity is drawn as its own mesh once loaded, remade when its form changes") {
    Fixture f;
    const auto made = f.run("create_entity", {{"shape", "rope"},
                                              {"position", {0.0, 3.0, 0.0}},
                                              {"scale", {4.0, 4.0, 4.0}},
                                              {"rope", {{"end", {2.0, 0.0, 0.0}}, {"slack", 1.2}}}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    GIANT_CHECK(made.value["rope"]["look"] == "rope" && made.value["rope"]["hold_end"] == true);
    for (int i = 0; i < 20 && f.ropes->meshes().count(id) == 0; ++i) f.frame_step();
    GIANT_CHECK(f.ropes->meshes().count(id) == 1);
    f.frame_step();
    const render::MeshId first = f.ropes->meshes().at(id);
    const render::Instance* drawn = f.drawing(first);
    GIANT_CHECK(drawn != nullptr);
    if (drawn != nullptr) {
        GIANT_CHECK(drawn->scale.x == 1.0f && drawn->scale.y == 1.0f); // its own size, not the scale
        GIANT_CHECK(drawn->position.y == 3.0);
    }
    GIANT_CHECK(f.renderer->skinned(first));
    auto got = f.run("get_ropes", {{"id", id}});
    GIANT_CHECK(got.ok && got.value["lines"] == 1 && got.value["drawn"] == 1 && got.value["waiting"] == 0);
    GIANT_CHECK_NEAR(got.value["line"]["metres"].get<double>(), 2.4, 1e-4);
    const usize points = got.value["line"]["points"].size();
    GIANT_CHECK(points >= 3 && points <= sim::k_max_rope_points);
    // Both ends held where they were set; the middle sags under them.
    GIANT_CHECK_NEAR(got.value["line"]["points"][0][1].get<double>(), 0.0, 1e-5);
    GIANT_CHECK_NEAR(got.value["line"]["points"][points - 1][0].get<double>(), 2.0, 1e-4);
    GIANT_CHECK(got.value["line"]["points"][points / 2][1].get<double>() < -0.3);
    GIANT_CHECK(f.ropes->poses() > 0);
    // Its weight changes how it moves, not its mesh.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"rope", {{"weight", 2.0}}}}).ok);
    for (int i = 0; i < 6; ++i) f.frame_step();
    GIANT_CHECK(f.ropes->meshes().at(id) == first);
    // A new look makes a new mesh, the old one showing until it is loaded.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"rope", {{"look", "chain"}, {"thickness", 0.06}}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->meshes().count(id) == 1 && f.ropes->meshes().at(id) == first);
    for (int i = 0; i < 20 && f.ropes->meshes().at(id) == first; ++i) f.frame_step();
    const render::MeshId second = f.ropes->meshes().at(id);
    GIANT_CHECK(second != first);
    f.frame_step();
    GIANT_CHECK(f.drawing(second) != nullptr && f.renderer->skinned(second));
    // Undo puts the rope's look back.
    GIANT_CHECK(f.run("undo").ok);
    for (int i = 0; i < 20 && f.ropes->meshes().at(id) == second; ++i) f.frame_step();
    GIANT_CHECK(f.ropes->meshes().at(id) != second);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["rope"]["look"] == "rope");
    // Hidden: gone. Shown again, then a cube: no line, its settings kept.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", false}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->meshes().empty() && f.ropes->ropes().stats().lines == 0);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", true}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().stats().lines == 1);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"shape", "cube"}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().stats().lines == 0);
    const auto cube = f.run("get_entity", {{"id", id}});
    GIANT_CHECK(cube.ok && cube.value.contains("rope"));
    // Numbers out of range are refused with the reason.
    GIANT_CHECK(!f.run("create_entity", {{"shape", "rope"}, {"rope", {{"slack", 9.0}}}}).ok);
    GIANT_CHECK(!f.run("create_entity", {{"shape", "rope"}, {"rope", {{"end", {0.0, 0.0, 0.0}}}}}).ok);
}

GIANT_TEST("rope: push_ropes wakes and throws a line; a rope is picked along its hang and is never a kit piece") {
    Fixture f;
    const auto made = f.run("create_entity", {{"shape", "rope"}, {"position", {0.0, 3.0, 0.0}}, {"rope", {{"hold_end", false}}}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    for (int i = 0; i < 600 && !(f.ropes->ropes().find(id) != nullptr && f.ropes->ropes().find(id)->asleep()); ++i) {
        f.frame_step();
    }
    const sim::Ropes::Line* line = f.ropes->ropes().find(id);
    GIANT_CHECK(line != nullptr && line->asleep());
    if (line == nullptr) return;
    // Free at its other end, it hangs straight down from its origin.
    GIANT_CHECK(std::fabs(line->points().back().x) < 0.05f && line->points().back().y < -2.0f);
    GIANT_CHECK(f.run("push_ropes", {{"position", {0.0, 2.0, 0.0}}, {"radius", 3.0}, {"velocity", {0.0, 0.0, -6.0}}}).ok);
    GIANT_CHECK(!f.ropes->ropes().find(id)->asleep());
    const u64 poses = f.ropes->poses();
    for (int i = 0; i < 10; ++i) f.frame_step();
    GIANT_CHECK(f.ropes->poses() > poses);
    GIANT_CHECK(f.ropes->ropes().find(id)->points().back().z < -0.1f);
    GIANT_CHECK(!f.run("push_ropes", {{"position", {0.0, 0.0, 0.0}}, {"radius", 0.0}, {"velocity", {0.0, 0.0, 0.0}}}).ok);
    // Picked where it hangs (below its origin), not along its `end`.
    const std::optional<PickHit> on = pick(f.state.scene, f.meshes.get(), Ray{{0.0, 2.0, 10.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(on && on->entity == id);
    GIANT_CHECK(!pick(f.state.scene, f.meshes.get(), Ray{{1.5, 3.0, 10.0}, {0.0f, 0.0f, -1.0f}}));
    const auto kit = f.run("create_kit", {{"name", "k"}, {"from_entities", {id}}});
    GIANT_CHECK(!kit.ok && kit.error.find("rope") != std::string::npos);
    GIANT_CHECK(!f.run("get_ropes", {{"id", id + 100}}).ok);
    // Commands see the scene's latest edits before a frame has.
    const auto other = f.run("create_entity", {{"shape", "rope"}, {"position", {10.0, 3.0, 0.0}}});
    GIANT_CHECK(other.ok);
    const world::EntityId second = other.value["id"].get<world::EntityId>();
    GIANT_CHECK(f.run("get_ropes", {{"id", second}}).ok);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {second}}}).ok);
    GIANT_CHECK(!f.run("get_ropes", {{"id", second}}).ok);
}

GIANT_TEST("rope: many ropes are made a few a frame and at most k_max_ropes are drawn") {
    Fixture f;
    const usize count = RopeState::k_max_ropes + 8;
    for (usize i = 0; i < count; ++i) {
        GIANT_CHECK(f.run("create_entity", {{"shape", "rope"},
                                            {"position", {double(i % 20) * 0.5, 3.0, double(i / 20) * 0.5}},
                                            {"rope", {{"end", {0.4, 0.0, 0.0}}, {"look", i % 2 == 0 ? "rope" : "chain"}}}})
                        .ok);
    }
    f.frame_step();
    GIANT_CHECK(f.ropes->meshes().size() <= f.ropes->meshes_per_frame);
    for (int i = 0; i < 200 && f.ropes->meshes().size() < RopeState::k_max_ropes; ++i) f.frame_step(4.0f);
    GIANT_CHECK(f.ropes->meshes().size() == RopeState::k_max_ropes);
    const auto got = f.run("get_ropes");
    GIANT_CHECK(got.ok && got.value["waiting"] == 8);
    GIANT_CHECK(got.value["simulated"].get<u32>() <= f.ropes->ropes().settings().max_simulated);
    GIANT_CHECK(got.value["unmoved"].get<u32>() + got.value["simulated"].get<u32>() + got.value["asleep"].get<u32>() <= got.value["lines"].get<u32>());
    GIANT_CHECK(got.value["resets"] == 0);
}

GIANT_TEST("rope: the scene's fixed cubes and balls keep a rope out, and follow edits") {
    Fixture f;
    // A tall crate under a loose rope whose end dangles into it; a ball; an egg, a crate that falls and a
    // swinging sign keep nothing out.
    const auto table = f.run("create_entity", {{"shape", "cube"}, {"position", {0.0, 1.25, 0.0}}, {"scale", {2.0, 2.5, 2.0}}});
    const auto ball = f.run("create_entity", {{"shape", "sphere"}, {"position", {30.0, 1.0, 0.0}}, {"scale", {2.0, 2.0, 2.0}}});
    const auto egg = f.run("create_entity", {{"shape", "sphere"}, {"position", {40.0, 1.0, 0.0}}, {"scale", {2.0, 1.0, 2.0}}});
    const auto loose = f.run("create_entity", {{"shape", "cube"}, {"position", {50.0, 1.0, 0.0}}, {"body", "dynamic"}});
    const auto sign = f.run("create_entity", {{"shape", "cube"}, {"position", {60.0, 1.0, 0.0}}, {"swing", {{"on", true}}}});
    GIANT_CHECK(table.ok && ball.ok && egg.ok && loose.ok && sign.ok);
    const auto made = f.run("create_entity", {{"shape", "rope"},
                                              {"position", {0.0, 4.0, 0.0}},
                                              {"rope", {{"end", {2.0, 0.0, 0.0}}, {"hold_end", false}, {"slack", 1.1}}}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    int frames = 0;
    for (; frames < 3000 && !(f.ropes->ropes().find(id) != nullptr && f.ropes->ropes().find(id)->asleep()); ++frames) f.frame_step();
    std::printf("    a rope's end on a crate: asleep after %d frames\n", frames);
    auto got = f.run("get_ropes", {{"id", id}});
    GIANT_CHECK(got.ok && got.value["solids"] == 2 && got.value["line"]["solids"] == 1);
    GIANT_CHECK(got.value["line"]["asleep"] == true && got.value["line"]["touching"].get<u32>() >= 2 && got.value["touching"] == got.value["line"]["touching"]);
    // No point of it is in the crate (its top 1.5 m under the rope's origin): its last 0.7 m lies on it.
    for (const auto& p : got.value["line"]["points"]) GIANT_CHECK(p[1].get<float>() > -1.501f);
    // The crate moved away (undoable as any edit): the rope wakes and hangs down past where it stood.
    const world::EntityId crate = table.value["id"].get<world::EntityId>();
    GIANT_CHECK(f.run("set_entity", {{"id", crate}, {"position", {20.0, 1.25, 0.0}}}).ok);
    got = f.run("get_ropes", {{"id", id}});
    GIANT_CHECK(got.ok && got.value["line"]["asleep"] == false);
    for (int i = 0; i < 600; ++i) f.frame_step();
    got = f.run("get_ropes", {{"id", id}});
    GIANT_CHECK(got.value["line"]["solids"] == 0 && got.value["line"]["touching"] == 0 && got.value["line"]["points"].back()[1].get<float>() < -2.0f);
    // Made to fall, it keeps nothing out; deleted, it is forgotten.
    GIANT_CHECK(f.run("set_entity", {{"id", crate}, {"body", "dynamic"}}).ok);
    GIANT_CHECK(f.run("get_ropes", Json::object()).value["solids"] == 1);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {ball.value["id"].get<world::EntityId>()}}}).ok);
    GIANT_CHECK(f.run("get_ropes", Json::object()).value["solids"] == 0);
}

GIANT_TEST("rope: characters as posed and the player keep a rope out; far ones are not asked about") {
    Fixture f;
    const auto made = f.run("create_entity", {{"shape", "rope"}, {"position", {0.0, 4.0, 0.0}}, {"rope", {{"end", {0.0, -3.0, 0.0}}, {"hold_end", false}, {"slack", 1.0}}}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    for (int i = 0; i < 30; ++i) f.frame_step();
    // A character of one limb (an arm held out level, 1.5 m under the rope's nail) walks through it at 1.2 m/s;
    // another stands a kilometre off.
    sim::HitShapes shapes;
    const DVec3 camera{0.0, 1.0, 6.0};
    const auto arm_at = [&](double x) {
        sim::HitCharacter one;
        one.capsules.push_back({{x, 2.5, -0.6}, {x, 2.5, 0.6}, 0.06f, 0, sim::k_no_zone});
        shapes.set(77, std::move(one));
    };
    sim::HitCharacter far_off;
    far_off.capsules.push_back({{1000.0, 0.5, 0.0}, {1000.0, 1.5, 0.0}, 0.3f, 0, sim::k_no_zone});
    shapes.set(78, std::move(far_off));
    u32 most = 0;
    float deepest = 0.0f, aside = 0.0f;
    // How far the rope's middle line is inside a limb (in the rope's space: its nail is at 4 m), looked at
    // along each piece, not only at its points.
    const auto inside = [](const Json& points, const Vec3& a, const Vec3& b, float reach) {
        float in = 0.0f;
        for (size_t k = 0; k + 1 < points.size(); ++k) {
            const Vec3 p{points[k][0].get<float>(), points[k][1].get<float>(), points[k][2].get<float>()};
            const Vec3 q{points[k + 1][0].get<float>(), points[k + 1][1].get<float>(), points[k + 1][2].get<float>()};
            for (float t : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
                const Vec3 at = p + (q - p) * t, run = b - a;
                const float on = std::clamp(dot(at - a, run) / length_squared(run), 0.0f, 1.0f);
                in = std::max(in, reach - length(at - (a + run * on)));
            }
        }
        return in;
    };
    for (int i = 0; i < 120; ++i) {
        const double x = -1.2 + 0.02 * i;
        arm_at(x);
        f.ropes->set_bodies(shapes, camera, nullptr);
        f.frame_step();
        const auto got = f.run("get_ropes", {{"id", id}});
        GIANT_CHECK(got.ok && got.value["bodies"] == 1); // (the far one is not given to the ropes)
        most = std::max(most, got.value["line"]["pressed"].get<u32>());
        GIANT_CHECK(got.value["pressed"] == got.value["line"]["pressed"]);
        // (The arm's middle line is at y -1.5 there; the rope is 2 cm thick.)
        deepest = std::max(deepest, inside(got.value["line"]["points"], {static_cast<float>(x), -1.5f, -0.6f}, {static_cast<float>(x), -1.5f, 0.6f}, 0.06f + 0.01f));
        for (const auto& p : got.value["line"]["points"]) aside = std::max(aside, p[0].get<float>());
    }
    std::printf("    an arm walked through a hanging rope: %u points against it at most, deepest %.4f m in, carried %.2f m aside\n", most, static_cast<double>(deepest), static_cast<double>(aside));
    GIANT_CHECK(most >= 1 && deepest < 0.01f && aside > 0.4f);
    GIANT_CHECK(f.run("get_ropes", {{"id", id}}).value["line"]["asleep"] == false);
    // The player's capsule is one more body, when there is one; with no character and no player there is none.
    // (The arm steps well aside first, and the rope hangs straight again: its tail is where the player will stand.)
    arm_at(-5.0);
    for (int i = 0; i < 600; ++i) {
        f.ropes->set_bodies(shapes, camera, nullptr);
        f.frame_step();
    }
    sim::RopeCapsule walker{{0.0, 0.4, 0.0}, {0.0, 1.4, 0.0}, 0.4f};
    f.ropes->set_bodies(shapes, camera, &walker);
    GIANT_CHECK(f.run("get_ropes", Json::object()).value["bodies"] == 2);
    u32 against_player = 0;
    for (int i = 0; i < 120; ++i) {
        f.ropes->set_bodies(shapes, camera, &walker);
        f.frame_step();
        against_player = std::max(against_player, f.run("get_ropes", {{"id", id}}).value["line"]["pressed"].get<u32>());
    }
    GIANT_CHECK(against_player >= 1); // (he stands in where it hung: it was pushed out of him)
    auto got = f.run("get_ropes", {{"id", id}});
    GIANT_CHECK(got.value["tight"] == 0 && got.value["line"]["tight"] == false);
    // No piece of it inside the player (his middle line from y -3.6 to -2.6 under the nail).
    GIANT_CHECK(inside(got.value["line"]["points"], {0.0f, -3.6f, 0.0f}, {0.0f, -2.6f, 0.0f}, 0.4f) <= 0.0f);
    // He walks on through where it hangs and 3 m beyond, at 1.5 m/s: it is carried on him, never in him, and
    // slides off (a rope with a free end is never pulled tight).
    float in_player = 0.0f, carried = 0.0f;
    u32 called_tight = 0;
    for (int i = 0; i < 240; ++i) {
        const double x = std::min(0.025 * i, 3.0);
        walker.a = {x, 0.4, 0.0}, walker.b = {x, 1.4, 0.0};
        f.ropes->set_bodies(shapes, camera, &walker);
        f.frame_step();
        got = f.run("get_ropes", {{"id", id}});
        in_player = std::max(in_player, inside(got.value["line"]["points"], {static_cast<float>(x), -3.6f, 0.0f}, {static_cast<float>(x), -2.6f, 0.0f}, 0.4f + 0.01f));
        for (const auto& p : got.value["line"]["points"]) carried = std::max(carried, p[0].get<float>());
        called_tight += got.value["line"]["tight"].get<bool>() ? 1u : 0u;
    }
    std::printf("    the player walked through it: %.4f m in him at most, carried %.2f m, called tight %u times\n", static_cast<double>(in_player), static_cast<double>(carried), called_tight);
    GIANT_CHECK(in_player < 0.01f && carried > 0.3f && called_tight == 0);
    shapes.clear();
    f.ropes->set_bodies(shapes, camera, nullptr);
    GIANT_CHECK(f.run("get_ropes", Json::object()).value["bodies"] == 0);
    // Left alone it comes to rest and sleeps again.
    int frames = 0;
    for (; frames < 3000 && !f.ropes->ropes().find(id)->asleep(); ++frames) {
        f.ropes->set_bodies(shapes, camera, nullptr);
        f.frame_step();
    }
    GIANT_CHECK(f.ropes->ropes().find(id)->asleep());
    // The rope deleted: no body is kept for no rope.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {id}}}).ok);
    arm_at(0.0);
    f.frame_step();
    f.ropes->set_bodies(shapes, camera, &walker);
    GIANT_CHECK(f.ropes->ropes().body_count() == 0);
}

namespace {

// How deep (metres) the world point `p` is in a piece of `kit` as `placed` has it, worked out from the placement
// inward, piece by piece (not as the ropes are told): 0 outside them all. A piece is where physics has it: its
// offset scaled by the placement's sizes, its own sizes times the placement's along its own axes. `down`: pieces not standing.
float deep_in_kit(const world::Kit& kit, const world::Transform& placed, const DVec3& p, const std::vector<u32>& down = {}) {
    const Vec3 ps = placed.scale;
    const DVec3 d = p - placed.position;
    const Vec3 v = rotate(conjugate(placed.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    float deepest = 0.0f;
    for (u32 i = 0; i < static_cast<u32>(kit.pieces.size()); ++i) {
        const world::KitPiece& piece = kit.pieces[i];
        if (std::find(down.begin(), down.end(), i) != down.end()) continue;
        const Vec3 at{static_cast<float>(piece.transform.position.x) * ps.x, static_cast<float>(piece.transform.position.y) * ps.y, static_cast<float>(piece.transform.position.z) * ps.z};
        const Vec3 w = rotate(conjugate(piece.transform.rotation), v - at);
        const Vec3 size{std::fabs(piece.transform.scale.x * ps.x), std::fabs(piece.transform.scale.y * ps.y), std::fabs(piece.transform.scale.z * ps.z)};
        float in = 0.0f;
        if (piece.shape == world::Shape::cube) {
            in = std::min({0.5f * size.x - std::fabs(w.x), 0.5f * size.y - std::fabs(w.y), 0.5f * size.z - std::fabs(w.z)});
        } else if (piece.shape == world::Shape::plane) {
            in = std::min({0.5f * size.x - std::fabs(w.x), 0.5f * size.z - std::fabs(w.z), -w.y, 0.5f + w.y}); // (a slab half a metre thick under it)
        } else if (piece.shape == world::Shape::sphere && std::fabs(size.x - size.y) < 1e-4f * size.x && std::fabs(size.y - size.z) < 1e-4f * size.x) {
            in = 0.5f * size.x - length(w);
        }
        deepest = std::max(deepest, in);
    }
    return deepest;
}

// How far (metres) the world point `p` is from the nearest piece of `kit` as `placed` has it (0: in or on one).
float gap_to_kit(const world::Kit& kit, const world::Transform& placed, const DVec3& p) {
    const Vec3 ps = placed.scale;
    const DVec3 d = p - placed.position;
    const Vec3 v = rotate(conjugate(placed.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    float nearest = 1.0e9f;
    for (const world::KitPiece& piece : kit.pieces) {
        const Vec3 at{static_cast<float>(piece.transform.position.x) * ps.x, static_cast<float>(piece.transform.position.y) * ps.y, static_cast<float>(piece.transform.position.z) * ps.z};
        Vec3 w = rotate(conjugate(piece.transform.rotation), v - at);
        const Vec3 size{std::fabs(piece.transform.scale.x * ps.x), std::fabs(piece.transform.scale.y * ps.y), std::fabs(piece.transform.scale.z * ps.z)};
        Vec3 half = size * 0.5f;
        if (piece.shape == world::Shape::sphere) {
            nearest = std::min(nearest, std::max(length(w) - half.x, 0.0f));
            continue;
        }
        if (piece.shape == world::Shape::plane) {
            w.y += 0.25f;
            half.y = 0.25f;
        } else if (piece.shape != world::Shape::cube) {
            continue;
        }
        const Vec3 out{std::max(std::fabs(w.x) - half.x, 0.0f), std::max(std::fabs(w.y) - half.y, 0.0f), std::max(std::fabs(w.z) - half.z, 0.0f)};
        nearest = std::min(nearest, length(out));
    }
    return nearest;
}

// A house: a floor, four walls, a pitched roof of two slabs, a ball on a post beside it, and what keeps no
// rope out (an egg, a mesh). `pitch` degrees.
world::Kit house(const char* name, float pitch) {
    world::Kit kit;
    kit.name = name;
    const auto piece = [&](world::Shape shape, Vec3 at, Vec3 scale, Quat turned = {}) {
        world::KitPiece p;
        p.shape = shape;
        p.transform.position = {static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.z)};
        p.transform.scale = scale;
        p.transform.rotation = turned;
        kit.pieces.push_back(p);
    };
    piece(world::Shape::plane, {0.0f, 0.02f, 0.0f}, {4.4f, 1.0f, 4.4f});
    piece(world::Shape::cube, {-2.0f, 1.25f, 0.0f}, {0.2f, 2.5f, 4.0f});
    piece(world::Shape::cube, {2.0f, 1.25f, 0.0f}, {0.2f, 2.5f, 4.0f});
    // (The end walls go up to the ridge: the gables are shut, no way in under the roof.)
    const float lean = degrees_to_radians(pitch), run = 1.25f / std::cos(lean), rise = 1.25f * std::tan(lean);
    piece(world::Shape::cube, {0.0f, 0.5f * (2.5f + rise), -2.0f}, {4.0f, 2.5f + rise, 0.2f});
    piece(world::Shape::cube, {0.0f, 0.5f * (2.5f + rise), 2.0f}, {4.0f, 2.5f + rise, 0.2f});
    piece(world::Shape::cube, {-1.25f, 2.5f + 0.5f * rise, 0.0f}, {2.0f * run + 0.3f, 0.2f, 4.6f}, quat_from_axis_angle({0, 0, 1}, lean));
    piece(world::Shape::cube, {1.25f, 2.5f + 0.5f * rise, 0.0f}, {2.0f * run + 0.3f, 0.2f, 4.6f}, quat_from_axis_angle({0, 0, 1}, -lean));
    piece(world::Shape::sphere, {0.0f, 1.0f, 3.5f}, {1.0f, 1.0f, 1.0f});
    piece(world::Shape::sphere, {0.0f, 1.0f, -3.5f}, {1.0f, 0.5f, 1.0f}); // an egg
    world::KitPiece vane;
    vane.shape = world::Shape::mesh;
    vane.mesh = "vane.glb";
    vane.transform.position = {0.0, 4.5, 0.0};
    kit.pieces.push_back(vane);
    return kit;
}
constexpr u32 k_house_solids = 8, k_house_roof_a = 5, k_house_roof_b = 6;

// The deepest the rope entity `id` lies in the kit as placed: its points, and (`along`) six places along each of
// its pieces besides (between two points on the slopes either side of a ridge a piece cuts the corner by design:
// what is asked of those is a looser bar).
float rope_in_kit(const Fixture& f, world::EntityId id, const world::Kit& kit, const world::Transform& placed, const std::vector<u32>& down = {}, bool along = false) {
    const sim::Ropes::Line* line = f.ropes->ropes().find(id);
    const world::Entity* e = f.state.scene.find(id);
    if (line == nullptr || e == nullptr) return 1.0e9f;
    float deepest = 0.0f;
    const std::vector<Vec3>& points = line->points();
    for (usize i = 0; i < points.size(); ++i) {
        const int parts = along && i + 1 < points.size() ? 6 : 1;
        for (int k = 0; k < parts; ++k) {
            const Vec3 at = parts == 1 ? points[i] : points[i] + (points[i + 1] - points[i]) * (static_cast<float>(k) / static_cast<float>(parts));
            const Vec3 w = rotate(e->transform.rotation, at);
            deepest = std::max(deepest, deep_in_kit(kit, placed, e->transform.position + DVec3{static_cast<double>(w.x), static_cast<double>(w.y), static_cast<double>(w.z)}, down));
        }
    }
    return deepest;
}

// How many places along the rope (its points and five between each two) are in the room of a house as placed
// (evenly sized): between its walls, over its floor and under its eaves. A line strung over the roof has no
// business there: one found there went through the roof or a wall, however clear of every piece it lies now.
u32 rope_in_room(const Fixture& f, world::EntityId id, const world::Transform& placed) {
    const sim::Ropes::Line* line = f.ropes->ropes().find(id);
    const world::Entity* e = f.state.scene.find(id);
    if (line == nullptr || e == nullptr) return 1000000;
    u32 in = 0;
    const std::vector<Vec3>& points = line->points();
    for (usize i = 0; i + 1 < points.size(); ++i) {
        for (int k = 0; k < 6; ++k) {
            const Vec3 at = points[i] + (points[i + 1] - points[i]) * (static_cast<float>(k) / 6.0f);
            const Vec3 w = rotate(e->transform.rotation, at);
            const DVec3 d = e->transform.position + DVec3{static_cast<double>(w.x), static_cast<double>(w.y), static_cast<double>(w.z)} - placed.position;
            const Vec3 v = rotate(conjugate(placed.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)}) * (1.0f / placed.scale.x);
            in += std::fabs(v.x) < 1.8f && std::fabs(v.z) < 1.8f && v.y > 0.1f && v.y < 2.3f ? 1u : 0u;
        }
    }
    return in;
}

} // namespace

GIANT_TEST("rope: a kit's pieces and a plane keep a rope out; kit edits, placements and pieces come loose are followed") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    scene.kits.push_back(house("house", 35.0f));
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.scale = {80.0f, 1.0f, 80.0f};
    scene.add(ground);
    world::Entity home;
    home.shape = world::Shape::kit;
    home.kit = "house";
    home.transform.rotation = quat_from_axis_angle({0, 1, 0}, degrees_to_radians(30.0f));
    home.transform.scale = {1.5f, 1.5f, 1.5f};
    const world::EntityId placed = scene.add(home);
    // A line strung over the ridge from tall post to tall post, with slack to lie on both slopes; another strung
    // low over the open ground, with slack to lie on it.
    const auto rope = [&](DVec3 from, Vec3 end, bool held, float slack) {
        world::Entity e;
        e.shape = world::Shape::rope;
        e.transform.position = from;
        e.rope.end = end;
        e.rope.hold_end = held;
        e.rope.slack = slack;
        return scene.add(e);
    };
    const Vec3 across = rotate(home.transform.rotation, Vec3{1.0f, 0.0f, 0.0f});
    const world::EntityId over = rope({-7.0 * static_cast<double>(across.x), 6.5, -7.0 * static_cast<double>(across.z)}, across * 14.0f, true, 1.25f);
    const world::EntityId dropped = rope({-14.0, 0.5, 6.0}, {6.0f, 0.0f, 0.0f}, true, 1.4f);
    const auto rest = [&](int most) {
        int frames = 0;
        for (; frames < most; ++frames) {
            f.frame_step();
            const sim::Ropes::Line* a = f.ropes->ropes().find(over);
            const sim::Ropes::Line* b = f.ropes->ropes().find(dropped);
            if (frames > 30 && a != nullptr && b != nullptr && a->asleep() && b->asleep()) break;
        }
        return frames;
    };
    const auto highest = [&](world::EntityId id) {
        float top = -1.0e9f;
        for (const Vec3& p : f.ropes->ropes().find(id)->points()) top = std::max(top, p.y);
        return static_cast<float>(scene.find(id)->transform.position.y) + top;
    };
    const auto lowest = [&](world::EntityId id) {
        float low = 1.0e9f;
        for (const Vec3& p : f.ropes->ropes().find(id)->points()) low = std::min(low, p.y);
        return static_cast<float>(scene.find(id)->transform.position.y) + low;
    };
    int frames = rest(4000);
    const world::Kit whole = scene.kits[0];
    GIANT_CHECK(f.ropes->ropes().solid_count() == k_house_solids + 1);
    // It lies over the roof (the eaves are 3.75 m up, the ridge over 5), in no piece; the other lies on the ground plane.
    std::printf("    over a kit house's roof: at rest after %d frames, highest %.2f m, %.4f m in a piece at most; the dropped one lies at %.3f m\n", frames,
                static_cast<double>(highest(over)), static_cast<double>(rope_in_kit(f, over, whole, home.transform)), static_cast<double>(lowest(dropped)));
    // (Its middle is on the ridge, over 5 m up: strung without the house it would sag to 1.25 m.)
    const std::vector<Vec3>& lies = f.ropes->ropes().find(over)->points();
    GIANT_CHECK(frames < 4000 && 6.5f + lies[lies.size() / 2].y > 4.9f && rope_in_kit(f, over, whole, home.transform) < 0.002f);
    // (Along its pieces too it is in none by more than a corner cut, and no part of it is in the room under the roof.)
    GIANT_CHECK(rope_in_kit(f, over, whole, home.transform, {}, true) < 0.16f && rope_in_room(f, over, home.transform) == 0);
    GIANT_CHECK(f.ropes->ropes().find(over)->touching() >= 4); // (those pressed on it at its last step: of the dozen that lie on it, a few)
    GIANT_CHECK(lowest(dropped) > -0.002f && lowest(dropped) < 0.05f && f.ropes->ropes().find(dropped)->touching() >= 4);
    // Its roof comes loose (a breakable kit struck, as physics tells it): the line falls in onto the walls and the floor.
    std::unordered_map<world::EntityId, std::vector<sim::PiecePose>> loose;
    f.ropes->set_loose(&loose);
    loose[placed].push_back({k_house_roof_a, {}});
    loose[placed].push_back({k_house_roof_b, {}});
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == k_house_solids - 2 + 1 && !f.ropes->ropes().find(over)->asleep());
    frames = rest(4000);
    std::printf("    its roof gone: at rest after %d frames, lowest %.2f m, %.4f m in a standing piece at most\n", frames, static_cast<double>(lowest(over)),
                static_cast<double>(rope_in_kit(f, over, whole, home.transform, {k_house_roof_a, k_house_roof_b})));
    GIANT_CHECK(rope_in_room(f, over, home.transform) > 0); // (it fell in)
    GIANT_CHECK(frames < 4000 && lowest(over) < 3.0f && rope_in_kit(f, over, whole, home.transform, {k_house_roof_a, k_house_roof_b}) < 0.002f);
    // Put back whole (the play stopped): the roof is there again, and lifts what lay where it stands.
    loose.clear();
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == k_house_solids + 1);
    frames = rest(4000);
    GIANT_CHECK(frames < 4000 && rope_in_kit(f, over, whole, home.transform) < 0.002f);
    // (It fell in while the roof was off, and is in the room still: the roof came back over it. Moved a
    // little it stays as it lies, in the room: a move does not lay a line anew. Strung anew over the roof
    // (its slack changed: a line made), it lies on it again.)
    GIANT_CHECK(rope_in_room(f, over, home.transform) > 0);
    scene.modify(over)->transform.position.y += 0.25;
    frames = rest(4000);
    GIANT_CHECK(frames < 4000 && rope_in_room(f, over, home.transform) > 0 && rope_in_kit(f, over, whole, home.transform) < 0.002f);
    scene.modify(over)->rope.slack = 1.26f;
    frames = rest(4000);
    const auto middle = [&] {
        const std::vector<Vec3>& points = f.ropes->ropes().find(over)->points();
        return static_cast<float>(scene.find(over)->transform.position.y) + points[points.size() / 2].y;
    };
    GIANT_CHECK(frames < 4000 && middle() > 4.9f && rope_in_room(f, over, home.transform) == 0);
    // The kit itself changed (a steeper roof for every placement): seen without any entity changing.
    scene.kits[0] = house("house", 50.0f);
    f.frame_step();
    GIANT_CHECK(!f.ropes->ropes().find(over)->asleep());
    frames = rest(4000);
    std::printf("    a steeper roof: at rest after %d frames, its middle %.2f m up, %.4f m in a piece at most (%.4f along its pieces)\n", frames, static_cast<double>(middle()),
                static_cast<double>(rope_in_kit(f, over, scene.kits[0], home.transform)), static_cast<double>(rope_in_kit(f, over, scene.kits[0], home.transform, {}, true)));
    GIANT_CHECK(frames < 4000 && rope_in_kit(f, over, scene.kits[0], home.transform) < 0.002f);
    // (The line lay on the old roof: where the new one, put there at once, came to stand over it, it is left under it.)
    // A kit edit that keeps the count of pieces (a wall moved out half a metre) is seen too.
    const float before = static_cast<float>(scene.kits[0].pieces[1].transform.position.x);
    scene.kits[0].pieces[1].transform.position.x = static_cast<double>(before) - 0.5;
    f.frame_step();
    GIANT_CHECK(!f.ropes->ropes().find(over)->asleep());
    frames = rest(4000);
    GIANT_CHECK(frames < 4000 && rope_in_kit(f, over, scene.kits[0], home.transform) < 0.002f);
    // Fewer pieces, an unknown kit, a placement with no body, one that swings, one deleted: each followed.
    scene.kits[0].pieces.resize(5);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 5 + 1);
    scene.modify(placed)->kit = "no such kit";
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 1);
    scene.modify(placed)->kit = "house";
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 5 + 1);
    scene.modify(placed)->body = world::BodyKind::none;
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 1);
    scene.modify(placed)->body = world::BodyKind::fixed;
    scene.modify(placed)->swing.on = true;
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 1);
    scene.modify(placed)->swing.on = false;
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 5 + 1);
    scene.remove(placed);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 1);
    f.ropes->set_loose(nullptr);
}

GIANT_TEST("rope: each shape a kit's piece may have keeps a rope out where physics has it: turned, unevenly sized, mirrored") {
    struct Case {
        const char* what;
        world::Shape shape;
        Vec3 at;       // the piece in the kit
        Vec3 size;
        Quat turned;
        float yaw;     // the placement
        Vec3 scale;
        bool keeps;    // (false: physics has it as something ropes do not mind yet, or as nothing)
    };
    const Case cases[] = {
        {"a cube", world::Shape::cube, {0.0f, 1.0f, 0.0f}, {2.0f, 2.0f, 2.0f}, {}, 0.0f, {1.0f, 1.0f, 1.0f}, true},
        {"a turned cube in a turned, unevenly sized placement", world::Shape::cube, {0.3f, 1.2f, 0.4f}, {1.0f, 2.0f, 3.0f}, quat_from_axis_angle({0, 1, 0}, 0.5f), 40.0f, {2.0f, 1.0f, 0.5f}, true},
        {"a tipped cube", world::Shape::cube, {0.0f, 1.4f, 0.0f}, {2.5f, 0.3f, 2.5f}, quat_from_axis_angle({0, 0, 1}, 0.6f), 115.0f, {1.3f, 1.3f, 1.3f}, true},
        {"a cube off to one side of a mirrored placement", world::Shape::cube, {0.9f, 1.0f, 0.0f}, {1.0f, 2.0f, 2.0f}, {}, 20.0f, {-1.2f, 1.2f, 1.2f}, true},
        {"a ball", world::Shape::sphere, {0.0f, 1.2f, 0.0f}, {2.0f, 2.0f, 2.0f}, {}, 70.0f, {1.3f, 1.3f, 1.3f}, true},
        {"a tilted plane in a turned, sized placement", world::Shape::plane, {0.0f, 1.2f, 0.0f}, {3.0f, 1.0f, 3.0f}, quat_from_axis_angle({0, 0, 1}, 0.4f), 70.0f, {1.5f, 1.5f, 1.5f}, true},
        {"a ball in an unevenly sized placement (an egg)", world::Shape::sphere, {0.0f, 1.2f, 0.0f}, {2.0f, 2.0f, 2.0f}, {}, 0.0f, {2.0f, 1.0f, 1.0f}, false},
        {"a ball under a centimetre", world::Shape::sphere, {0.0f, 1.2f, 0.0f}, {0.005f, 0.005f, 0.005f}, {}, 0.0f, {1.0f, 1.0f, 1.0f}, false},
        {"a mesh", world::Shape::mesh, {0.0f, 1.2f, 0.0f}, {2.0f, 2.0f, 2.0f}, {}, 0.0f, {1.0f, 1.0f, 1.0f}, false},
    };
    for (const Case& c : cases) {
        Fixture f;
        world::Scene& scene = f.state.scene;
        world::Kit kit;
        kit.name = "one";
        world::KitPiece piece;
        piece.shape = c.shape;
        if (c.shape == world::Shape::mesh) piece.mesh = "thing.glb";
        piece.transform.position = {static_cast<double>(c.at.x), static_cast<double>(c.at.y), static_cast<double>(c.at.z)};
        piece.transform.scale = c.size;
        piece.transform.rotation = c.turned;
        kit.pieces.push_back(piece);
        scene.kits.push_back(kit);
        world::Entity placed;
        placed.shape = world::Shape::kit;
        placed.kit = "one";
        placed.transform.rotation = quat_from_axis_angle({0, 1, 0}, degrees_to_radians(c.yaw));
        placed.transform.scale = c.scale;
        scene.add(placed);
        // Two lines strung high across where the piece is (found from the kit outward), crossing over it, with
        // slack to sag 3.3 m: onto it, or through where it would be.
        const Vec3 local{c.at.x * c.scale.x, c.at.y * c.scale.y, c.at.z * c.scale.z};
        const Vec3 middle = rotate(placed.transform.rotation, local);
        world::EntityId lines[2];
        for (int k = 0; k < 2; ++k) {
            world::Entity e;
            e.shape = world::Shape::rope;
            const Vec3 way = k == 0 ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
            e.transform.position = {static_cast<double>(middle.x - 4.0f * way.x), 4.5, static_cast<double>(middle.z - 4.0f * way.z)};
            e.rope.end = way * 8.0f;
            e.rope.hold_end = true;
            e.rope.slack = 1.3f;
            lines[k] = scene.add(e);
        }
        int frames = 0;
        for (; frames < 4000; ++frames) {
            f.frame_step();
            if (frames > 30 && f.ropes->ropes().find(lines[0])->asleep() && f.ropes->ropes().find(lines[1])->asleep()) break;
        }
        float deepest = 0.0f, nearest = 1.0e9f;
        u32 touching = 0;
        for (const world::EntityId id : lines) {
            deepest = std::max(deepest, rope_in_kit(f, id, kit, placed.transform));
            const sim::Ropes::Line& line = *f.ropes->ropes().find(id);
            touching += line.touching();
            for (const Vec3& p : line.points()) {
                nearest = std::min(nearest, gap_to_kit(kit, placed.transform, scene.find(id)->transform.position + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)}));
            }
        }
        std::printf("    %s: %zu solids, at rest after %d frames, %u points against it, %.4f m in it at most, %.4f m from it at the nearest\n", c.what,
                    f.ropes->ropes().solid_count(), frames, touching, static_cast<double>(deepest), static_cast<double>(nearest));
        GIANT_CHECK(frames < 4000);
        if (c.keeps) {
            // Kept out of where it is, and lying against where it is (half the rope's 4 cm from it): the solid
            // is neither somewhere else nor of another size.
            GIANT_CHECK(f.ropes->ropes().solid_count() == 1 && touching >= 2 && deepest < 0.002f && nearest < 0.02f + 0.01f);
        } else {
            GIANT_CHECK(f.ropes->ropes().solid_count() == 0 && touching == 0);
        }
    }
}

GIANT_TEST("rope: solids refused for want of room are taken once there is room") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    // (Followed without drawing: thirty thousand cubes drawn by the null renderer would take the test's time.)
    const auto follow = [&] {
        const giant::test::Work t0;
        f.ropes->follow(scene, scene.take_changes());
        return t0.ms();
    };
    scene.kits.push_back(house("house", 35.0f));
    // More fixed cubes than are kept, then a house: the last cubes and the house's pieces are refused.
    constexpr u32 k_over = 20;
    std::vector<world::EntityId> cubes;
    for (u32 i = 0; i < sim::k_max_rope_solids + k_over; ++i) {
        world::Entity e;
        e.transform.position = {1000.0 + 3.0 * (i % 512), 0.5, 3.0 * (i / 512)};
        cubes.push_back(scene.add(e));
    }
    (void)follow();
    world::Entity home;
    home.shape = world::Shape::kit;
    home.kit = "house";
    const world::EntityId placed = scene.add(home);
    world::Entity r;
    r.shape = world::Shape::rope;
    r.transform.position = {-7.0, 6.5, 0.0};
    r.rope.end = {14.0f, 0.0f, 0.0f};
    r.rope.hold_end = true;
    r.rope.slack = 1.25f;
    const world::EntityId over = scene.add(r);
    (void)follow();
    GIANT_CHECK(f.ropes->ropes().solid_count() == sim::k_max_rope_solids);
    for (int i = 0; i < 120; ++i) f.ropes->update(wind(0.0f), {0.0, 1.0, 6.0}, 1.0 / 60.0);
    GIANT_CHECK(f.ropes->ropes().find(over)->solids() == 0 && rope_in_room(f, over, home.transform) > 0); // (nothing of the house keeps it out)
    // While full, nothing is given again each frame (following costs nothing to speak of).
    double idle = 0.0;
    for (int i = 0; i < 20; ++i) idle = std::max(idle, follow());
    // Room made (cubes deleted): every one refused is taken at the next follow, the house's pieces too.
    for (u32 i = 0; i < 100; ++i) scene.remove(cubes[i]);
    (void)follow();
    GIANT_CHECK(f.ropes->ropes().solid_count() == sim::k_max_rope_solids + k_over - 100 + k_house_solids);
    GIANT_CHECK(!f.ropes->ropes().find(over)->asleep());
    for (int i = 0; i < 5; ++i) {
        (void)follow();
        f.ropes->update(wind(0.0f), {0.0, 1.0, 6.0}, 1.0 / 60.0);
    }
    GIANT_CHECK(f.ropes->ropes().find(over)->solids() >= 4);
    // The house moved while full of others' solids again: its pieces are still its own (given again, not refused).
    scene.modify(placed)->transform.position.x = 0.5;
    (void)follow();
    GIANT_CHECK(f.ropes->ropes().solid_count() == sim::k_max_rope_solids + k_over - 100 + k_house_solids);
    std::printf("    full of solids, a frame's follow: %.3f ms at most\n", idle);
#ifdef NDEBUG
    GIANT_CHECK(idle < 2.0); // (a loose bar, for a loaded machine)
#endif
}

GIANT_TEST("rope: a kit of thousands of pieces costs little to follow: placed, edited, coming down a piece a frame") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    const auto follow = [&] {
        const giant::test::Work t0;
        f.ropes->follow(scene, scene.take_changes());
        return t0.ms();
    };
    // (The kits are watched only while there are ropes.)
    world::Entity r;
    r.shape = world::Shape::rope;
    r.transform.position = {0.0, 6.0, 0.0};
    scene.add(r);
    // A kit of 4,096 pieces placed seven times (28,672 solids): followed as it is placed, as the kit is edited
    // (every placement given again), and as one placement comes down a piece a frame.
    world::Kit big;
    big.name = "big";
    for (u32 i = 0; i < world::k_max_kit_pieces; ++i) {
        world::KitPiece p;
        p.transform.position = {0.6 * (i % 16), 0.3 + 0.6 * ((i / 16) % 16), 0.6 * (i / 256)};
        p.transform.scale = {0.5f, 0.5f, 0.5f};
        big.pieces.push_back(p);
    }
    scene.kits.push_back(big);
    std::vector<world::EntityId> towers;
    for (int k = 0; k < 7; ++k) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "big";
        e.transform.position = {2000.0 + 40.0 * k, 0.0, 0.0};
        towers.push_back(scene.add(e));
    }
    const double placing = follow();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 7 * world::k_max_kit_pieces);
    double quiet = 0.0;
    for (int i = 0; i < 20; ++i) quiet = std::max(quiet, follow()); // (nothing changed: the kits' hash only)
    scene.kits[0].pieces[77].transform.position.y += 0.1;
    const double edit = follow();
    std::unordered_map<world::EntityId, std::vector<sim::PiecePose>> loose;
    f.ropes->set_loose(&loose);
    double collapse = 0.0;
    for (u32 i = 0; i < 600; ++i) {
        loose[towers[3]].push_back({i * 5, {}});
        collapse = std::max(collapse, follow());
    }
    GIANT_CHECK(f.ropes->ropes().solid_count() == 7 * world::k_max_kit_pieces - 600);
    loose.clear();
    const double whole = follow();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 7 * world::k_max_kit_pieces);
    std::printf("    seven placements of a 4,096-piece kit: placed in %.1f ms, a frame with nothing changed %.3f ms, the kit edited %.1f ms, a frame of one coming down "
                "%.2f ms at most, put back whole %.2f ms\n",
                placing, quiet, edit, collapse, whole);
#ifdef NDEBUG
    // (Loose bars, for a loaded machine: an order over what it takes.)
    GIANT_CHECK(quiet < 3.0 && edit < 100.0 && collapse < 10.0 && whole < 10.0);
#endif
    f.ropes->set_loose(nullptr);
}

GIANT_TEST("rope: a breakable kit's roof knocked down by a blow (the real physics) lets the rope on it fall; stopping puts both back") {
    Fixture f;
    PhysicsState physics;
    PlayState play{physics};
    f.state.physics = &physics;
    f.state.play = &play;
    register_physics_commands(f.commands, f.state);
    f.ropes->set_loose(&physics.piece_poses());
    f.moved = &physics.poses();
    GIANT_CHECK(f.run("create_entity", {{"shape", "plane"}, {"scale", {100, 1, 100}}}).ok);
    const Json wall_x = {{"shape", "cube"}, {"position", {1.9, 1.5, 0}}, {"scale", {0.2, 3, 3.6}}};
    const Json wall_w = {{"shape", "cube"}, {"position", {-1.9, 1.5, 0}}, {"scale", {0.2, 3, 3.6}}};
    const Json roof = {{"shape", "cube"}, {"position", {0, 3.1, 0}}, {"scale", {4.2, 0.2, 4}}};
    GIANT_CHECK(f.run("create_kit", {{"name", "hut"}, {"breakable", true}, {"pieces", {wall_x, wall_w, roof}}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "hut"}, {"breakable", true}, {"strength", 2000}, {"hold", 0}}).ok); // (never weighed: the roof stands on one wall till that goes too)
    const auto placed = f.run("create_entity", {{"kit", "hut"}, {"position", {0, 0, 0}}});
    GIANT_CHECK(placed.ok);
    const world::EntityId hut = placed.value["id"].get<world::EntityId>();
    // A line over its flat roof (its top 3.2 m up) from tall post to tall post, with slack to lie on it.
    const auto made = f.run("create_entity", {{"shape", "rope"}, {"position", {-5.0, 4.5, 0.0}}, {"rope", {{"end", {10.0, 0.0, 0.0}}, {"hold_end", true}, {"slack", 1.2}}}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    const auto rest = [&] {
        int frames = 0;
        for (; frames < 4000; ++frames) {
            f.frame_step();
            if (frames > 30 && f.ropes->ropes().find(id)->asleep()) break;
        }
        return frames < 4000;
    };
    const auto middle = [&] {
        const std::vector<Vec3>& points = f.ropes->ropes().find(id)->points();
        return 4.5f + points[points.size() / 2].y;
    };
    GIANT_CHECK(rest() && f.ropes->ropes().solid_count() == 4 && f.ropes->ropes().find(id)->touching() >= 8 && middle() > 3.2f && middle() < 3.3f);
    // Both walls struck out while simulating: the roof comes down with them, and the line with the roof.
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("impact", {{"point", {2.3, 1.5, 0}}, {"radius", 0.5}, {"impulse", 8000}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 3 && !f.ropes->ropes().find(id)->asleep()); // (a wall gone: the roof stands on the other yet)
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2}}).ok);
    const auto struck = f.run("impact", {{"point", {-2.3, 1.5, 0}}, {"radius", 0.5}, {"impulse", 8000}});
    GIANT_CHECK(struck.ok && physics.piece_poses().count(hut) == 1 && physics.piece_poses().at(hut).size() == 3);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 1);
    // (The pieces fall as bodies, the roof from under the line: it comes down after it.)
    // How deep the line's deepest point is in a loose piece where physics has it (its thickness counted).
    const auto in_fallen = [&] {
        float deepest = 0.0f;
        const sim::Ropes::Line& line = *f.ropes->ropes().find(id);
        const float half = 0.5f * line.settings().thickness;
        for (const sim::PiecePose& piece : physics.piece_poses().at(hut)) {
            for (const Vec3& point : line.points()) {
                const DVec3 d = DVec3{-5.0 + static_cast<double>(point.x), 4.5 + static_cast<double>(point.y), static_cast<double>(point.z)} - piece.at.position;
                const Vec3 q = rotate(conjugate(piece.at.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
                deepest = std::max(deepest, half + std::min({0.5f * std::fabs(piece.at.scale.x) - std::fabs(q.x), 0.5f * std::fabs(piece.at.scale.y) - std::fabs(q.y), 0.5f * std::fabs(piece.at.scale.z) - std::fabs(q.z)}));
            }
        }
        return deepest;
    };
    float in_falling = 0.0f;
    u32 touched_falling = 0;
    for (int frame = 0; frame < 240; ++frame) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
        f.frame_step();
        in_falling = std::max(in_falling, in_fallen());
        touched_falling += f.ropes->ropes().find(id)->touching() > 0 ? 1u : 0u;
    }
    GIANT_CHECK(rest());
    // (Its pieces lie on the ground, bodies still: the line is out of them where they lie, on the roof where it came down.)
    const float in_pieces = in_fallen();
    std::printf("    the hut knocked down: the line's middle lies %.2f m up (it lay on the roof at 3.2); deepest in a piece as they fell %.3f m (touching them in %u of 240 frames), in a fallen one %.3f m; %zu movers, touching %u\n",
                static_cast<double>(middle()), static_cast<double>(in_falling), touched_falling, static_cast<double>(in_pieces), f.ropes->ropes().mover_count(), f.ropes->ropes().find(id)->touching());
    GIANT_CHECK(middle() < 2.0f && middle() > -0.002f && in_pieces < 0.01f && f.ropes->ropes().mover_count() == 3);
    GIANT_CHECK(touched_falling >= 10 && in_falling < 0.01f); // (the roof came down through where the line lay, and was not in it)
    // Stopped: the hut whole again, its roof where the line hangs. The line is left under it (put there at once).
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && physics.piece_poses().empty());
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == 4);
    GIANT_CHECK(rest());
    world::Kit hut_kit = *f.state.scene.find_kit("hut");
    GIANT_CHECK(rope_in_kit(f, id, hut_kit, f.state.scene.find(hut)->transform) < 0.002f);
    f.ropes->set_loose(nullptr);
}

GIANT_TEST("rope: a crate dropped on a strung line and a ball dropped down a hanging rope (the real physics) push them aside and are not in them; stopping puts all back; made fixed or taken away, they are followed") {
    Fixture f;
    PhysicsState physics;
    PlayState play{physics};
    f.state.physics = &physics;
    f.state.play = &play;
    register_physics_commands(f.commands, f.state);
    f.moved = &physics.poses();
    GIANT_CHECK(f.run("create_entity", {{"shape", "plane"}, {"scale", {100, 1, 100}}}).ok);
    const auto id_of = [&](const Json& args) {
        const auto made = f.run("create_entity", args);
        GIANT_CHECK(made.ok);
        return made.ok ? made.value["id"].get<world::EntityId>() : world::EntityId{0};
    };
    // A line between posts 3.2 m up whose middle hangs clear of the ground (with the slack to lie on it under a
    // crate 0.4 m wide: a wider one would have it taut, and taken through), a crate over its middle; a rope hanging
    // to a hand above the ground, a ball in its way a metre and a half down it (the rope leans on it).
    const world::EntityId line = id_of({{"shape", "rope"}, {"position", {-3.0, 3.2, 0.0}}, {"rope", {{"end", {6.0, 0.0, 0.0}}, {"hold_end", true}, {"slack", 1.5}}}});
    const world::EntityId hung = id_of({{"shape", "rope"}, {"position", {0.0, 5.0, 4.0}}, {"rope", {{"end", {0.0, -4.9, 0.0}}, {"hold_end", false}, {"slack", 1.0}}}});
    const world::EntityId crate = id_of({{"shape", "cube"}, {"position", {0.0, 5.0, 0.0}}, {"scale", {0.4, 0.6, 0.7}}, {"body", "dynamic"}});
    const world::EntityId ball = id_of({{"shape", "sphere"}, {"position", {0.25, 3.5, 4.0}}, {"scale", {0.8, 0.8, 0.8}}, {"body", "dynamic"}});
    const auto rest = [&](std::initializer_list<world::EntityId> lines) {
        for (int frames = 0; frames < 9000; ++frames) { // (a long rope leaning on a ball takes a minute or two)
            f.frame_step();
            bool all = frames > 30;
            for (const world::EntityId id : lines) all = all && f.ropes->ropes().find(id)->asleep();
            if (all) return true;
        }
        return false;
    };
    // Not simulating: the crate and the ball hang in the air where the scene has them, and are movers there (at rest).
    const auto tip = [&] { return f.ropes->ropes().find(hung)->points().back(); };
    const bool rested0 = rest({line, hung});
    GIANT_CHECK(f.run("get_ropes").value["movers"] == 2);
    GIANT_CHECK(rested0 && f.ropes->ropes().mover_count() == 2 && f.ropes->ropes().solid_count() == 1 && f.ropes->ropes().find(hung)->touching() > 0);
    const Vec3 leant = tip();
    const auto middle_up = [&] {
        const std::vector<Vec3>& points = f.ropes->ropes().find(line)->points();
        return 3.2f + points[points.size() / 2].y;
    };
    const float hung_at = middle_up(); // the line's middle before anything falls: in the air
    GIANT_CHECK(hung_at > 0.2f && f.ropes->ropes().find(line)->touching() == 0 && std::fabs(leant.x) > 0.05f);
    // How deep a rope's deepest point is in a body, where physics has it (the scene, if it has not moved it).
    const auto deep_in = [&](world::EntityId rope, world::EntityId body) {
        const world::Entity& e = *f.state.scene.find(body);
        const auto posed = physics.poses().find(body);
        const world::Transform& at = posed != physics.poses().end() ? posed->second : e.transform;
        const world::Entity& r = *f.state.scene.find(rope);
        float deepest = 0.0f;
        for (const Vec3& point : f.ropes->ropes().find(rope)->points()) {
            const Vec3 w = rotate(r.transform.rotation, point);
            const DVec3 d = r.transform.position + DVec3{static_cast<double>(w.x), static_cast<double>(w.y), static_cast<double>(w.z)} - at.position;
            const Vec3 q = rotate(conjugate(at.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
            const Vec3 half = Vec3{std::fabs(e.transform.scale.x), std::fabs(e.transform.scale.y), std::fabs(e.transform.scale.z)} * 0.5f;
            deepest = std::max(deepest, e.shape == world::Shape::sphere ? half.x - length(q) : std::min({half.x - std::fabs(q.x), half.y - std::fabs(q.y), half.z - std::fabs(q.z)}));
        }
        return deepest;
    };
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    float deep_crate = 0.0f, deep_ball = 0.0f, aside = 0.0f, lowest = 1.0e9f;
    u32 touched_crate = 0, touched_ball = 0, frames_in_crate = 0;
    for (int frame = 0; frame < 60 * 6; ++frame) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
        f.frame_step();
        deep_crate = std::max(deep_crate, deep_in(line, crate));
        frames_in_crate += deep_in(line, crate) > 0.03f ? 1u : 0u;
        deep_ball = std::max(deep_ball, deep_in(hung, ball));
        touched_crate += f.ropes->ropes().find(line)->touching() > 0 ? 1u : 0u;
        touched_ball += f.ropes->ropes().find(hung)->touching() > 0 ? 1u : 0u;
        for (const Vec3& point : f.ropes->ropes().find(hung)->points()) aside = std::max(aside, std::fabs(point.x));
        const std::vector<Vec3>& points = f.ropes->ropes().find(line)->points();
        lowest = std::min(lowest, 3.2f + points[points.size() / 2].y);
    }
    const double crate_y = physics.poses().at(crate).position.y, ball_y = physics.poses().at(ball).position.y;
    std::printf("    the line's middle hung %.2f m up; touching the crate in %u frames, the ball in %u\n", static_cast<double>(hung_at), touched_crate, touched_ball);
    std::printf("    the crate came down to %.2f m and the ball to %.2f m; deepest in the crate %.3f m, in the ball %.3f m; the line's middle came down to %.2f m, the hanging rope was pushed %.2f m aside\n",
                crate_y, ball_y, static_cast<double>(deep_crate), static_cast<double>(deep_ball), static_cast<double>(lowest), static_cast<double>(aside));
    GIANT_CHECK(crate_y < 0.5 && ball_y < 0.6 && touched_crate > 10 && touched_ball > 3);
    // (Caught between the crate and the ground as it lands (at 9 m/s: 15 cm a frame, and a few centimetres into
    // the ground itself), the line is in the crate for a frame or two, and lies under it after: nothing lifts a
    // crate off a rope.)
    // The crate took the line's middle down with it, from where it hung to the ground.
    GIANT_CHECK(deep_crate < 0.16f && frames_in_crate <= 3 && deep_ball < 0.02f && aside > 0.1f && lowest < 0.05f && hung_at - lowest > 0.2f);
    const bool rested = rest({line, hung});
    std::printf("    at rest %d: in the crate %.3f m, in the ball %.3f m\n", rested ? 1 : 0, static_cast<double>(deep_in(line, crate)), static_cast<double>(deep_in(hung, ball)));
    GIANT_CHECK(rested && deep_in(line, crate) < 0.03f && deep_in(hung, ball) < 0.01f && f.ropes->ropes().stats().resets == 0);
    // Stopped: both back up in the air at once (a leap: nothing is thrown), the ropes free again and at rest as before.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && physics.poses().empty());
    const bool rested2 = rest({line, hung});
    std::printf("    stopped: rested %d (line %d, hung %d), in the crate %.4f, in the ball %.4f\n", rested2 ? 1 : 0, f.ropes->ropes().find(line)->asleep() ? 1 : 0, f.ropes->ropes().find(hung)->asleep() ? 1 : 0, static_cast<double>(deep_in(line, crate)), static_cast<double>(deep_in(hung, ball)));
    GIANT_CHECK(rested2 && deep_in(line, crate) < 0.002f && deep_in(hung, ball) < 0.002f);
    std::printf("    stopped: the hanging rope's end is %.3f m from where it leant on the ball before\n", static_cast<double>(length(tip() - leant)));
    GIANT_CHECK(length(tip() - leant) < 0.3f && f.ropes->ropes().find(hung)->touching() > 0);
    // A body no longer one that moves (made fixed) is a solid that stands; taken away, it is neither.
    GIANT_CHECK(f.run("set_entity", {{"id", crate}, {"body", "fixed"}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().mover_count() == 1 && f.ropes->ropes().solid_count() == 2);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {ball, crate}}}).ok);
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().mover_count() == 0 && f.ropes->ropes().solid_count() == 1);
    // The rope that leant on the ball wakes with it gone, and hangs straight.
    GIANT_CHECK(!f.ropes->ropes().find(hung)->asleep());
    const bool rested3 = rest({hung});
    GIANT_CHECK(rested3 && std::fabs(tip().x) < 0.05f && f.ropes->ropes().find(hung)->touching() == 0);
    f.moved = nullptr;
}

GIANT_TEST("rope: a lantern that swings in the wind is a mover where its swing has it: a rope blown against it lies on it there, and is not in it") {
    Fixture f;
    SwingState swing(f.renderer.get(), f.meshes.get());
    f.swung = &swing.poses();
    const auto id_of = [&](const Json& args) {
        const auto made = f.run("create_entity", args);
        GIANT_CHECK(made.ok);
        return made.ok ? made.value["id"].get<world::EntityId>() : world::EntityId{0};
    };
    // The wind is along +z: the rope hangs upwind of the lantern and is blown onto it.
    const world::EntityId lantern = id_of({{"shape", "cube"}, {"position", {0.0, 2.0, 0.0}}, {"scale", {0.5, 0.6, 0.5}}, {"swing", {{"on", true}, {"length", 0.6}, {"weight", 1.5}}}});
    const world::EntityId rope = id_of({{"shape", "rope"}, {"position", {0.0, 4.5, -0.5}}, {"rope", {{"end", {0.0, -3.5, 0.0}}, {"hold_end", false}, {"slack", 1.0}}}});
    const auto deep = [&] { // in the lantern where it swings
        const world::Entity& e = *f.state.scene.find(lantern);
        const world::Transform& at = swing.poses().count(lantern) != 0 ? swing.poses().at(lantern) : e.transform;
        float deepest = 0.0f;
        for (const Vec3& point : f.ropes->ropes().find(rope)->points()) {
            const DVec3 d = DVec3{static_cast<double>(point.x), 4.5 + static_cast<double>(point.y), -0.5 + static_cast<double>(point.z)} - at.position;
            const Vec3 q = rotate(conjugate(at.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
            deepest = std::max(deepest, std::min({0.25f - std::fabs(q.x), 0.3f - std::fabs(q.y), 0.25f - std::fabs(q.z)}));
        }
        return deepest;
    };
    float deepest = 0.0f, swung_off = 0.0f;
    u32 touched = 0;
    for (int frame = 0; frame < 60 * 20; ++frame) {
        swing.follow(f.state.scene, f.state.scene.untaken_changes());
        swing.update(wind(14.0f), {0.0, 1.0, 6.0}, 1.0 / 60.0);
        f.frame_step(14.0f);
        if (frame < 60) continue; // (as it is blown onto it)
        deepest = std::max(deepest, deep());
        touched += f.ropes->ropes().find(rope)->touching() > 0 ? 1u : 0u;
        if (swing.poses().count(lantern) != 0) swung_off = std::max(swung_off, static_cast<float>(swing.poses().at(lantern).position.z));
    }
    std::printf("    the lantern swung %.2f m downwind; the rope touched it in %u frames, deepest %.4f m; movers %zu\n", static_cast<double>(swung_off), touched, static_cast<double>(deepest), f.ropes->ropes().mover_count());
    GIANT_CHECK(f.ropes->ropes().mover_count() == 1 && f.ropes->ropes().solid_count() == 0 && swung_off > 0.05f && touched > 100 && deepest < 0.01f && f.ropes->ropes().stats().resets == 0);
    // Its swing switched off, it is a solid that stands.
    GIANT_CHECK(f.run("set_entity", {{"id", lantern}, {"swing", {{"on", false}}}}).ok);
    swing.follow(f.state.scene, f.state.scene.untaken_changes());
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().mover_count() == 0 && f.ropes->ropes().solid_count() == 1);
    f.swung = nullptr;
}

namespace {

// A town: houses of four kits on a grid, each turned and sized its own way, a line strung over each one's roof
// every which way and lines strung low over the open ground; as they settle roofs come loose, a kit is changed
// under its placements, houses are moved and taken away. Looked at every 30 frames and at the end.
// `bodies` false: the houses have no bodies (the control: what the measure finds when nothing keeps a rope out).
struct Town {
    u32 houses = 0;
    u32 lines = 0;
    usize solids = 0;
    bool counts_right = true; // the solids kept were those expected, at every stage
    u32 looks = 0;
    u32 in_pieces = 0;       // looks at a line that found a point of it over 5 mm in a standing piece (after its first second)
    float deepest = 0.0f;    // the worst of those
    float deepest_along = 0.0f; // and along its pieces
    u32 in_rooms = 0;        // looks at a line over a house never opened or moved that found it in the room under the roof
    u32 roofed = 0;          // such houses at the end
    u32 on_roofs = 0;        // whose line lies against something (with none of it in the room: the roof)
    u32 awake = 0;           // lines not at rest at the end
    int frames_to_rest = 0;
    u32 waited = 0;          // lines without a turn in the first frames
};

Town town(u32 seed, bool bodies, int side) {
    Fixture f;
    Town t;
    world::Scene& scene = f.state.scene;
    const float pitches[4] = {20.0f, 30.0f, 40.0f, 52.0f};
    const char* names[4] = {"house a", "house b", "house c", "house d"};
    for (int k = 0; k < 4; ++k) scene.kits.push_back(house(names[k], pitches[k]));
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.scale = {400.0f, 1.0f, 400.0f};
    scene.add(ground);
    const auto unit = [&] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    struct Home {
        world::EntityId id = 0;
        world::EntityId line = 0;
        u32 kit = 0;
        world::Transform at;
        std::vector<u32> down;
        bool gone = false;
        bool opened = false; // its roof came off or it was moved: its line may rightly be in its room
    };
    std::vector<Home> homes;
    for (int z = 0; z < side; ++z) {
        for (int x = 0; x < side; ++x) {
            Home h;
            h.kit = static_cast<u32>(unit() * 3.999f);
            h.at.position = {(x - (side - 1) * 0.5) * 16.0 + static_cast<double>(unit()), 0.0, (z - (side - 1) * 0.5) * 16.0 + 6.0 + static_cast<double>(unit())};
            h.at.rotation = quat_from_axis_angle({0, 1, 0}, unit() * 6.2831853f);
            const float size = 0.7f + 0.8f * unit();
            h.at.scale = {size, size, size};
            world::Entity e;
            e.shape = world::Shape::kit;
            e.kit = names[h.kit];
            e.transform = h.at;
            e.body = bodies ? world::BodyKind::fixed : world::BodyKind::none;
            h.id = scene.add(e);
            // From one side to the other through the air well over the ridge, turned any way about the house.
            const Quat turn = quat_from_axis_angle({0, 1, 0}, unit() * 6.2831853f);
            const float reach = (5.5f + 2.0f * unit()) * size, up = (5.6f + unit()) * size + 0.5f;
            const Vec3 way = rotate(turn, Vec3{1.0f, 0.0f, 0.0f});
            world::Entity r;
            r.shape = world::Shape::rope;
            r.transform.position = h.at.position + DVec3{static_cast<double>(-way.x * reach), static_cast<double>(up), static_cast<double>(-way.z * reach)};
            r.rope.end = way * (2.0f * reach) + Vec3{0.0f, (unit() - 0.5f) * 1.5f, 0.0f};
            r.rope.hold_end = true;
            r.rope.slack = 1.1f + 0.35f * unit();
            r.rope.thickness = 0.02f + 0.08f * unit();
            r.rope.look = unit() < 0.3f ? world::RopeLook::chain : world::RopeLook::rope;
            h.line = scene.add(r);
            homes.push_back(h);
        }
    }
    // Lines strung low over the open ground between the houses, with slack to lie on it (the ground a plane).
    std::vector<world::EntityId> low;
    for (usize k = 0; k < homes.size(); k += 4) {
        world::Entity e;
        e.shape = world::Shape::rope;
        e.transform.position = homes[k].at.position + DVec3{8.0 - 2.0, 0.3 + static_cast<double>(unit()) * 0.4, 8.0};
        e.rope.end = {3.0f + unit(), 0.0f, unit() - 0.5f};
        e.rope.hold_end = true;
        e.rope.slack = 1.2f + 0.3f * unit();
        low.push_back(scene.add(e));
    }
    t.houses = static_cast<u32>(homes.size());
    t.lines = static_cast<u32>(homes.size() + low.size());
    std::unordered_map<world::EntityId, std::vector<sim::PiecePose>> loose;
    f.ropes->set_loose(&loose);
    const auto count = [&] {
        usize expected = 1;
        for (const Home& h : homes) {
            if (h.gone || !bodies) continue;
            for (u32 i = 0; i < static_cast<u32>(scene.kits[h.kit].pieces.size()); ++i) {
                const world::KitPiece& p = scene.kits[h.kit].pieces[i];
                const bool keeps = p.shape == world::Shape::cube || p.shape == world::Shape::plane ||
                                   (p.shape == world::Shape::sphere && p.transform.scale.x == p.transform.scale.y);
                if (keeps && std::find(h.down.begin(), h.down.end(), i) == h.down.end()) ++expected;
            }
        }
        t.solids = f.ropes->ropes().solid_count();
        if (t.solids != expected) t.counts_right = false;
    };
    int frame = 0;
    int settled_at = 0; // the frame the town last changed: lines are given a second after it to come out of what came over them
    const auto look = [&](bool last) {
        t.awake = 0;
        t.roofed = 0;
        t.on_roofs = 0;
        const bool judged = frame - settled_at >= 60;
        const auto one = [&](world::EntityId id, const Home* over) {
            const sim::Ropes::Line* line = f.ropes->ropes().find(id);
            const world::Entity* e = scene.find(id);
            if (line == nullptr || e == nullptr) {
                ++t.in_pieces; // (a line gone is a fault)
                return;
            }
            t.awake += line->asleep() ? 0u : 1u;
            ++t.looks;
            float worst = 0.0f, along = 0.0f;
            for (const Vec3& p : line->points()) worst = std::max(worst, -(static_cast<float>(e->transform.position.y) + p.y)); // (under the ground)
            for (const Home& h : homes) {
                if (h.gone) continue;
                const DVec3 d = h.at.position - e->transform.position;
                if (d.x * d.x + d.z * d.z > 40.0 * 40.0) continue;
                worst = std::max(worst, rope_in_kit(f, id, scene.kits[h.kit], h.at, h.down));
                if (last) along = std::max(along, rope_in_kit(f, id, scene.kits[h.kit], h.at, h.down, true));
            }
            if (judged || last) {
                t.deepest = std::max(t.deepest, worst);
                t.deepest_along = std::max(t.deepest_along, along);
                t.in_pieces += worst > 0.005f ? 1u : 0u;
            }
            if (over == nullptr || over->gone || over->opened) return;
            const u32 room = rope_in_room(f, id, over->at);
            t.in_rooms += room > 0 ? 1u : 0u;
            if (last) {
                ++t.roofed;
                t.on_roofs += room == 0 && line->touching() >= 1 ? 1u : 0u;
            }
        };
        for (const Home& h : homes) one(h.line, &h);
        for (const world::EntityId id : low) one(id, nullptr);
    };
    const auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            f.frame_step();
            if (++frame % 30 == 0) look(false);
        }
    };
    const auto changed = [&] {
        run(2);
        count();
        settled_at = frame;
    };
    changed();
    t.waited = f.ropes->ropes().stats().waiting;
    run(600);
    // Roofs come loose off every third house, a slab at a time.
    for (usize k = 0; k < homes.size(); k += 3) {
        homes[k].down.push_back(k_house_roof_a);
        homes[k].opened = true;
        if (bodies) loose[homes[k].id].push_back({k_house_roof_a, {}});
    }
    changed();
    run(40);
    for (usize k = 0; k < homes.size(); k += 3) {
        homes[k].down.push_back(k_house_roof_b);
        if (bodies) loose[homes[k].id].push_back({k_house_roof_b, {}});
    }
    changed();
    run(300);
    // A kit changed under its placements: every "house b" gets a steeper roof, up into what lay on the old one.
    // (Their lines lay on the old roofs, and may be left under the new, put there at once: no longer judged by the room.)
    scene.kits[1] = house(names[1], 58.0f);
    for (Home& h : homes) h.opened = h.opened || h.kit == 1;
    changed();
    run(300);
    // Houses moved (with their lines left where they were strung), turned, sized anew; some taken away; some
    // put back whole.
    for (usize k = 1; k < homes.size(); k += 5) {
        Home& h = homes[k];
        h.at.rotation = quat_from_axis_angle({0, 1, 0}, unit() * 6.2831853f);
        const float size = h.at.scale.x * (0.85f + 0.3f * unit());
        h.at.scale = {size, size, size};
        h.at.position.x += static_cast<double>(unit() - 0.5f);
        h.opened = true;
        scene.modify(h.id)->transform = h.at;
    }
    for (usize k = 2; k < homes.size(); k += 7) {
        homes[k].gone = true;
        scene.remove(homes[k].id);
        loose.erase(homes[k].id);
    }
    for (usize k = 0; k < homes.size(); k += 6) {
        if (homes[k].gone) continue;
        homes[k].down.clear();
        loose.erase(homes[k].id);
    }
    changed();
    // They come to rest, in calm air, each in its turn.
    const int from = frame;
    look(false);
    while (frame - from < 12000 && t.awake > 0) {
        run(120);
        look(false);
    }
    t.frames_to_rest = frame - from;
    look(true);
    count();
    f.ropes->set_loose(nullptr);
    return t;
}

} // namespace

GIANT_TEST("rope stress: lines strung over towns of kit houses, as roofs come loose and kits and houses change; none goes through a piece, all rest") {
#ifdef NDEBUG
    constexpr int k_side = 7; // 49 houses, 62 lines (over the budget: they take turns)
    std::vector<u32> seeds = {90210, 7, 19};
#else
    constexpr int k_side = 3;
    std::vector<u32> seeds = {90210};
#endif
    if (const std::string asked = giant::environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds = {static_cast<u32>(std::strtoul(asked.c_str(), nullptr, 10))};
    for (const u32 seed : seeds) {
        const Town t = town(seed, true, k_side);
        std::printf("    town %u: %u houses, %zu solids, %u lines (%u waited for a turn at first); %u looks: %u in a standing piece (deepest %.4f m, %.4f along the pieces at the "
                    "end), %u in a room under a whole roof; at rest after %d frames (%u awake); %u of %u lines over whole roofs lie on them\n",
                    seed, t.houses, t.solids, t.lines, t.waited, t.looks, t.in_pieces, static_cast<double>(t.deepest), static_cast<double>(t.deepest_along), t.in_rooms,
                    t.frames_to_rest, t.awake, t.on_roofs, t.roofed);
        GIANT_CHECK(t.counts_right && t.awake == 0);
        // No point of any line in a standing piece at any look (a second after the town last changed), no line
        // over a whole roof ever in the room under it, and at the end none is in a piece along its pieces either
        // beyond the corner a piece may cut (15 cm: a rope over the top of a thin wall has a point either side of it).
        GIANT_CHECK(t.in_pieces == 0 && t.deepest < 0.005f && t.in_rooms == 0 && t.deepest_along < 0.16f);
        // (The lines met the houses: most over a whole roof lie on it. A short one may hang clear.)
        GIANT_CHECK(t.roofed >= 3 && t.on_roofs * 10 >= t.roofed * 7 && t.looks > 100);
    }
    // The control: the same town with no bodies to its houses. The same measure finds the lines in the pieces
    // and in the rooms, so it is not blind.
    const Town open = town(seeds[0], false, k_side);
    std::printf("    the control (houses with no bodies): %u of %u looks found a line in a piece (deepest %.2f m), %u in a room\n", open.in_pieces, open.looks,
                static_cast<double>(open.deepest), open.in_rooms);
    GIANT_CHECK(open.counts_right && open.solids == 1);
    GIANT_CHECK(open.in_pieces * 4 >= open.looks && open.in_rooms * 8 >= open.looks && open.deepest > 0.05f);
}

namespace {

// Ropes tied to things, with the real physics: stepped and drawn as main does it.
struct TieFixture : Fixture {
    PhysicsState physics;
    PlayState play{physics};
    DVec3 camera{0.0, 2.0, 6.0};
    TieFixture() {
        state.physics = &physics;
        state.play = &play;
        register_physics_commands(commands, state);
        register_prefab_commands(commands, state);
        register_viewport_commands(commands, state);
        moved = &physics.poses();
        ropes->set_loose(&physics.bodies().piece_poses());
    }
    world::EntityId make(const Json& args) {
        const auto made = run("create_entity", args);
        if (!made.ok) std::printf("    create_entity: %s\n", made.error.c_str());
        GIANT_CHECK(made.ok);
        return made.ok ? made.value["id"].get<world::EntityId>() : world::EntityId{0};
    }
    void tick(double seconds = 1.0 / 60.0) {
        const world::SceneChanges changed = state.scene.take_changes();
        ropes->follow(state.scene, changed);
        physics.world().set_tethers(ropes->tethers(state.scene, physics.bodies()));
        physics.update(state.scene, changed, seconds);
        const RopeState::Poses* const maps[] = {&physics.poses()};
        ropes->follow_ties(state.scene, maps);
        ropes->set_movers(state.scene, maps, camera);
        ropes->update(wind(0.0f), camera, seconds);
    }
    void run_for(double seconds) {
        for (double t = 0.0; t < seconds; t += 1.0 / 60.0) tick();
    }
    world::Transform place(world::EntityId id) const {
        const auto it = physics.poses().find(id);
        return it != physics.poses().end() ? it->second : state.scene.find(id)->transform;
    }
    DVec3 on(world::EntityId id, const Vec3& at) const {
        const world::Transform t = place(id);
        const Vec3 v = rotate(t.rotation, Vec3{at.x * t.scale.x, at.y * t.scale.y, at.z * t.scale.z});
        return t.position + DVec3{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
    }
    // Where a rope's end is drawn, in the world.
    DVec3 end_of(world::EntityId rope, bool last) const {
        const world::Transform& t = state.scene.find(rope)->transform;
        const std::vector<Vec3>& points = ropes->ropes().find(rope)->points();
        const Vec3 v = rotate(t.rotation, last ? points.back() : points.front());
        return t.position + DVec3{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
    }
};

double apart(const DVec3& a, const DVec3& b) {
    const DVec3 d = a - b;
    return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}

} // namespace

GIANT_TEST("rope ties: a crate tied to a rope by {} hangs from it, follows an edit, falls when untied or the rope goes, and all of it is undone, saved and read back") {
    TieFixture f;
    (void)f.make({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const world::EntityId beam = f.make({{"name", "beam"}, {"position", {0, 6, 0}}, {"scale", {4, 0.2, 0.2}}});
    const world::EntityId crate = f.make({{"name", "crate"}, {"position", {0.0, 3.0, 0.0}}, {"scale", {0.6, 0.6, 0.6}}, {"body", "dynamic"}, {"mass", 40}});
    // From under the beam to just over the crate: tied to what each end is at.
    const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0.0, 5.9, 0.0}},
                                         {"rope", {{"end", {0.0, -2.55, 0.0}}, {"slack", 1.05}, {"tie_start", Json::object()}, {"tie_end", Json::object()}}}});
    const world::RopeSettings made = f.state.scene.find(rope)->rope;
    GIANT_CHECK(made.tie_start.to == beam && made.tie_end.to == crate);
    GIANT_CHECK(std::fabs(made.tie_start.at.y + 0.5f) < 1e-3f && std::fabs(made.tie_end.at.y - 0.5f) < 1e-3f);
    // Refused: itself, nothing there, another rope, nothing near.
    GIANT_CHECK(!f.run("set_entity", {{"id", rope}, {"rope", {{"tie_end", {{"to", rope}}}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", rope}, {"rope", {{"tie_end", {{"to", 9999}}}}}}).ok);
    const world::EntityId other = f.make({{"shape", "rope"}, {"position", {30, 30, 30}}});
    GIANT_CHECK(!f.run("set_entity", {{"id", rope}, {"rope", {{"tie_end", {{"to", other}}}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", other}, {"rope", {{"tie_end", Json::object()}}}}).ok);
    GIANT_CHECK(f.state.scene.find(rope)->rope == made);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const double length = 2.55 * 1.05;
    double worst = 0.0, off = 0.0;
    for (int k = 0; k < 600; ++k) {
        f.tick();
        const double far_off = apart(f.on(beam, made.tie_start.at), f.on(crate, made.tie_end.at));
        worst = std::max(worst, far_off - length);
        off = std::max(off, apart(f.end_of(rope, true), f.on(crate, made.tie_end.at)));
    }
    GIANT_CHECK(worst < 0.05 && f.place(crate).position.y > 2.5 && off < 0.15);
    // The beam moved: the crate comes with it.
    GIANT_CHECK(f.run("set_entity", {{"id", beam}, {"position", {3, 6, 0}}}).ok);
    f.run_for(20.0);
    GIANT_CHECK(std::fabs(f.place(crate).position.x - 3.0) < 0.3 && f.place(crate).position.y > 2.5);
    GIANT_CHECK(f.run("get_ropes", {{"id", rope}}).value["line"]["tied_to"] == Json::array({beam, crate}));
    // step_physics (no frame between) holds too.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 5}}).ok && f.place(crate).position.y > 2.5);
    // Saved and read back the same.
    world::Scene read;
    const auto refused = world::load_scene(world::save_scene(f.state.scene), read);
    if (refused) std::printf("    %s\n", refused->message.c_str());
    GIANT_CHECK(!refused && read.find(rope)->rope == made);
    // Untied, it falls; undone, it is caught again on its way or hangs after a restart.
    GIANT_CHECK(f.run("set_entity", {{"id", rope}, {"rope", {{"tie_end", nullptr}}}}).ok);
    GIANT_CHECK(!f.state.scene.find(rope)->rope.tie_end.tied());
    f.run_for(3.0);
    GIANT_CHECK(f.place(crate).position.y < 0.5);
    GIANT_CHECK(f.commands.undo() && f.state.scene.find(rope)->rope == made);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.run_for(5.0);
    GIANT_CHECK(f.place(crate).position.y > 2.5);
    // The rope deleted: it falls. Put back, and the beam deleted: the rope's own place holds it.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {rope}}}).ok);
    f.run_for(3.0);
    GIANT_CHECK(f.place(crate).position.y < 0.5);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.run("delete_entities", {{"ids", {beam}}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.run_for(5.0);
    GIANT_CHECK(f.place(crate).position.y > 2.5);
    GIANT_CHECK(f.run("get_ropes", {{"id", rope}}).value["line"]["tied_to"] == Json::array({0, crate}));
}

GIANT_TEST("rope ties: copies and prefab instances are tied to their own things, also unpacked, saved, joined later and undone") {
    TieFixture f;
    const world::EntityId beam = f.make({{"name", "beam"}, {"position", {0, 6, 0}}, {"scale", {1, 0.2, 0.2}}});
    const world::EntityId crate = f.make({{"name", "crate"}, {"position", {0, 3, 0}}, {"scale", {0.6, 0.6, 0.6}}, {"body", "dynamic"}});
    const world::EntityId rope = f.make({{"name", "rope"}, {"shape", "rope"}, {"position", {0.0, 5.9, 0.0}},
                                         {"rope", {{"end", {0.0, -2.55, 0.0}}, {"tie_start", {{"to", beam}}}, {"tie_end", {{"to", crate}}}}}});
    const auto ends = [&](world::EntityId id) {
        const world::Entity& e = *f.state.scene.find(id);
        return std::array<world::EntityId, 2>{world::tied_to(f.state.scene, e, e.rope.tie_start), world::tied_to(f.state.scene, e, e.rope.tie_end)};
    };
    using Two = std::array<world::EntityId, 2>;
    // All three copied: the copy's own. The rope and crate alone: the same beam. The rope alone: the same things.
    auto copied = f.run("duplicate_entities", {{"ids", {rope, beam, crate}}, {"offset", {5, 0, 0}}});
    GIANT_CHECK(copied.ok);
    GIANT_CHECK((ends(copied.value["ids"][0].get<u64>()) == Two{copied.value["ids"][1].get<u64>(), copied.value["ids"][2].get<u64>()}));
    copied = f.run("duplicate_entities", {{"ids", {crate, rope}}, {"offset", {0, 0, 5}}});
    GIANT_CHECK((ends(copied.value["ids"][1].get<u64>()) == Two{beam, copied.value["ids"][0].get<u64>()}));
    copied = f.run("duplicate_entities", {{"ids", {rope}}, {"offset", {0, 0, -5}}});
    const u64 lone = copied.value["ids"][0].get<u64>();
    GIANT_CHECK((ends(lone) == Two{beam, crate}));
    GIANT_CHECK(f.commands.undo() && f.commands.redo() && (ends(lone) == Two{beam, crate}));
    // A prefab: every instance's rope is tied to its own, and none of it counts as an override.
    GIANT_CHECK(f.run("create_prefab", {{"name", "hoist"}, {"from_entities", {beam, crate, rope}}}).ok);
    GIANT_CHECK((ends(rope) == Two{beam, crate}) && f.state.scene.find(rope)->rope.tie_end.part == 2);
    const auto a = f.run("place_prefab", {{"name", "hoist"}, {"position", {0, 0, 30}}});
    GIANT_CHECK(a.ok);
    const auto id = [&](const ai::CommandResult& r, usize k) { return r.value["ids"][k].get<u64>(); };
    GIANT_CHECK((ends(id(a, 2)) == Two{id(a, 0), id(a, 1)}));
    GIANT_CHECK(f.run("get_prefabs", {{"id", id(a, 2)}}).value["members"][2]["overrides"] == Json::array());
    // Tied by hand to one of its own instance: by its part again.
    GIANT_CHECK(f.run("set_entity", {{"id", id(a, 2)}, {"rope", {{"tie_end", {{"to", id(a, 0)}}}}}}).ok);
    GIANT_CHECK(f.state.scene.find(id(a, 2))->rope.tie_end.part == 1 && (ends(id(a, 2)) == Two{id(a, 0), id(a, 0)}));
    GIANT_CHECK(f.commands.undo());
    // The whole instance copied, its rope copied alone, and it unpacked.
    const auto b = f.run("duplicate_entities", {{"ids", {id(a, 2), id(a, 1), id(a, 0)}}, {"offset", {0, 0, 30}}});
    GIANT_CHECK((ends(id(b, 0)) == Two{id(b, 2), id(b, 1)}));
    const auto c = f.run("duplicate_entities", {{"ids", {id(a, 2)}}});
    GIANT_CHECK((ends(id(c, 0)) == Two{id(a, 0), id(a, 1)}) && f.state.scene.find(id(c, 0))->prefab.name.empty());
    GIANT_CHECK(f.run("unpack_prefab", {{"id", id(a, 0)}}).ok);
    GIANT_CHECK((ends(id(a, 2)) == Two{id(a, 0), id(a, 1)}) && f.state.scene.find(id(a, 2))->rope.tie_end.to == id(a, 1));
    // One that joins later: a second crate under the first, on a rope of its own.
    const world::EntityId low = f.make({{"name", "low"}, {"position", {0, 1, 0}}, {"scale", {0.4, 0.4, 0.4}}, {"body", "dynamic"}});
    const world::EntityId line = f.make({{"name", "line"}, {"shape", "rope"}, {"position", {0, 2.7, 0}},
                                         {"rope", {{"end", {0, -1.5, 0}}, {"tie_start", {{"to", crate}}}, {"tie_end", {{"to", low}}}}}});
    GIANT_CHECK(f.run("apply_prefab", {{"id", beam}, {"add", {line, low}}}).ok);
    GIANT_CHECK((ends(line) == Two{crate, low}));
    const auto d = f.run("place_prefab", {{"name", "hoist"}, {"position", {0, 6, 90}}});
    GIANT_CHECK((ends(id(d, 3)) == Two{id(d, 1), id(d, 4)}) && (ends(id(d, 2)) == Two{id(d, 0), id(d, 1)}));
    // Saved and read back: the same ties.
    world::Scene read;
    const auto refused = world::load_scene(world::save_scene(f.state.scene), read);
    if (refused) std::printf("    %s\n", refused->message.c_str());
    GIANT_CHECK(!refused);
    for (const world::Entity& e : f.state.scene.entities()) GIANT_CHECK(!refused && read.find(e.id)->rope == e.rope);
    // And they hold where they are placed.
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.run_for(6.0);
    GIANT_CHECK(f.place(id(d, 4)).position.y > 0.4 && f.place(low).position.y > 0.4);
    // The prefab deleted: the instances' ropes are tied to the same things, by id.
    GIANT_CHECK(f.run("delete_prefab", {{"name", "hoist"}, {"unpack", true}}).ok);
    GIANT_CHECK((ends(id(d, 3)) == Two{id(d, 1), id(d, 4)}) && f.state.scene.find(id(d, 3))->rope.tie_end.part == 0);
}

GIANT_TEST("rope ties: far off, where ropes do not swing, a tied rope still goes with what it is tied to") {
    TieFixture f;
    f.camera = {0.0, 2.0, 500.0};
    const world::EntityId box = f.make({{"position", {0, 5, 0}}});
    const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0, 4.5, 0}}, {"rope", {{"end", {0, -3, 0}}, {"hold_end", false}, {"tie_start", {{"to", box}}}}}});
    double off = 0.0;
    for (int k = 0; k < 300; ++k) {
        f.state.scene.modify(box)->transform.position.x += 0.2;
        f.tick();
        off = std::max(off, apart(f.end_of(rope, false), f.on(box, f.state.scene.find(rope)->rope.tie_start.at)));
    }
    std::printf("    at most %.2f m off, 500 m away\n", off);
    GIANT_CHECK(off < 1.25 && f.ropes->ropes().stats().simulated == 0);
}

GIANT_TEST("rope ties: what a scene is saved with loads again: tied to a person, and a prefab's part to an entity whose id is its key") {
    const auto same_after = [](const TieFixture& f) {
        world::Scene again;
        const auto bad = world::load_scene(world::save_scene(f.state.scene), again);
        if (bad) std::printf("    %s\n", bad->message.c_str());
        GIANT_CHECK(!bad && again.prefabs == f.state.scene.prefabs);
        for (const world::Entity& e : f.state.scene.entities()) {
            GIANT_CHECK(e.shape != world::Shape::rope || (again.find(e.id) != nullptr && again.find(e.id)->rope == e.rope));
        }
    };
    TieFixture f;
    const world::EntityId beam = f.make({{"position", {0, 6, 0}}});
    const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0, 5.5, 0}}, {"rope", {{"tie_start", {{"to", beam}}}}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "p"}, {"from_entities", {rope}}}).ok);
    GIANT_CHECK(f.state.scene.prefabs.front().parts.front().id == beam); // (the first part's key: 1, as the beam's id)
    same_after(f);
    world::Entity person;
    person.person = 7;
    person.name = "Ann";
    person.transform.position = {10.0, 1.0, 0.0};
    const world::EntityId ann = f.state.scene.add(person);
    const world::EntityId leash = f.make({{"shape", "rope"}, {"position", {10, 1.6, 0}}, {"rope", {{"tie_start", Json::object()}}}});
    GIANT_CHECK(f.state.scene.find(leash)->rope.tie_start.to == ann);
    world::Scene again;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), again) && again.find(leash)->rope.tie_start.to == ann);
}

GIANT_TEST("rope ties: an end is tied to what it is at: a crate on a floor, the skin of a ball, the wall of a kit, a part by its key") {
    TieFixture f;
    const auto start = [&](world::EntityId id) { return f.state.scene.find(id)->rope.tie_start; };
    const auto rope_at = [&](double x, double y, double z, const Json& tie) {
        return f.make({{"shape", "rope"}, {"position", {x, y, z}}, {"rope", {{"end", {0, 3, 0}}, {"tie_start", tie}}}});
    };
    const world::EntityId floor = f.make({{"shape", "plane"}, {"scale", {100, 20, 100}}});
    const world::EntityId crate = f.make({{"position", {0, 0.2, 0}}, {"scale", {0.4, 0.4, 0.4}}});
    for (const double y : {0.401, 0.42, 0.55}) GIANT_CHECK(start(rope_at(0, y, 0, Json::object())).to == crate);
    GIANT_CHECK(start(rope_at(5, 0.3, 0, Json::object())).to == floor);
    GIANT_CHECK(!f.run("create_entity", {{"shape", "rope"}, {"position", {20, 5, 0}}, {"rope", {{"tie_start", Json::object()}}}}).ok); // (in the air)
    const world::EntityId ball = f.make({{"shape", "sphere"}, {"position", {40, 10, 0}}, {"scale", {4, 4, 4}}});
    const Vec3 on_ball = start(rope_at(41.9, 11.9, 1.9, {{"to", ball}})).at;
    GIANT_CHECK(std::abs(length(on_ball) - 0.5f) < 1e-3f);
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", {{{"shape", "cube"}, {"scale", {10, 3, 0.2}}, {"position", {0, 1.5, 0}}}}}}).ok);
    const world::EntityId wall = f.make({{"kit", "wall"}, {"position", {-30, 0, 0}}, {"scale", {1, 2, 1}}});
    const world::EntityId near_it = f.make({{"position", {-30, 1, 4}}});
    GIANT_CHECK(start(rope_at(-30, 1.55, 4, Json::object())).to == near_it); // (not the wall, whose reach is over it)
    const world::RopeTie on_wall = start(rope_at(-30, 4, 1, {{"to", wall}}));
    GIANT_CHECK(on_wall.to == wall && length(on_wall.at - Vec3{0.0f, 2.0f, 0.1f}) < 1e-3f);

    // Given back as it is told, by id and by part; asked again where it is now; what it was tied to gone.
    const world::EntityId beam = f.make({{"position", {0, 60, 0}}});
    const world::EntityId rope = rope_at(0, 59.5, 0, {{"to", beam}});
    const auto give_back = [&] {
        const world::RopeSettings had = f.state.scene.find(rope)->rope;
        const Json told = f.run("get_entity", {{"id", rope}}).value["rope"];
        const auto set = f.run("set_entity", {{"id", rope}, {"rope", told}});
        if (!set.ok) std::printf("    %s\n", set.error.c_str());
        GIANT_CHECK(set.ok && f.state.scene.find(rope)->rope == had);
    };
    give_back();
    GIANT_CHECK(f.run("create_prefab", {{"name", "h"}, {"from_entities", {beam, rope}}}).ok);
    GIANT_CHECK(start(rope).part != 0);
    give_back();
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.run("set_entity", {{"id", rope}, {"position", {0.3, 59.5, 0}}, {"rope", {{"tie_start", {{"to", beam}}}}}}).ok);
    GIANT_CHECK(std::abs(start(rope).at.x - 0.3f) < 1e-3f);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {beam}}}).ok);
    const world::EntityId other = f.make({{"position", {0, 60, 0}}});
    GIANT_CHECK(f.run("set_entity", {{"id", rope}, {"rope", {{"tie_start", Json::object()}}}}).ok);
    GIANT_CHECK(start(rope).to == other);
}

GIANT_TEST("rope ties: a rope tied to one that joins its prefab is no change of its own, and takes the prefab's later ones") {
    TieFixture f;
    const world::EntityId beam = f.make({{"position", {0, 6, 0}}});
    const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0, 5.5, 0}}, {"rope", {{"end", {0, -2, 0}}, {"tie_start", {{"to", beam}}}}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "h"}, {"from_entities", {beam, rope}}}).ok);
    const world::EntityId there = f.run("place_prefab", {{"name", "h"}, {"position", {20, 0, 0}}}).value["ids"][1].get<world::EntityId>();
    const world::EntityId crate = f.make({{"position", {0, 3, 0}}});
    GIANT_CHECK(f.run("set_entity", {{"id", rope}, {"rope", {{"tie_end", {{"to", crate}}}}}}).ok);
    const world::RopeSettings had = f.state.scene.find(rope)->rope;
    GIANT_CHECK(f.run("apply_prefab", {{"id", rope}, {"add", {crate}}}).ok);
    GIANT_CHECK(f.state.scene.find(rope)->rope == f.state.scene.find(there)->rope && f.state.scene.find(rope)->rope.tie_end.part != 0);
    GIANT_CHECK(f.run("set_entity", {{"id", there}, {"rope", {{"thickness", 0.2}}}}).ok && f.run("apply_prefab", {{"id", there}}).ok);
    GIANT_CHECK(f.state.scene.find(rope)->rope.thickness == 0.2f);
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.commands.undo());
    GIANT_CHECK(f.state.scene.find(rope)->rope == had);
}

GIANT_TEST("rope ties: what hangs from a wall that is smashed comes down with the piece it is tied to, and so does what hangs as a kit") {
    TieFixture f;
    (void)f.make({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const Json two = {{{"shape", "cube"}, {"scale", {0.5, 0.5, 0.5}}, {"position", {0.25, 0, 0}}}, {{"shape", "cube"}, {"scale", {0.5, 0.5, 0.5}}, {"position", {-0.25, 0, 0}}}};
    GIANT_CHECK(f.run("create_kit", {{"name", "k"}, {"breakable", true}, {"strength", 1}, {"pieces", two}}).ok);
    const world::EntityId wall = f.make({{"kit", "k"}, {"position", {0, 9, 0}}});
    const world::EntityId crate = f.make({{"position", {0.3, 5, 0}}, {"scale", {0.5, 0.5, 0.5}}, {"body", "dynamic"}});
    const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0.3, 8.75, 0}}, {"rope", {{"end", {0, -3.5, 0}}, {"tie_start", {{"to", wall}}}, {"tie_end", {{"to", crate}}}}}});
    const world::EntityId hung = f.make({{"kit", "k"}, {"position", {20, 5, 0}}, {"body", "dynamic"}});
    const world::EntityId holds = f.make({{"shape", "rope"}, {"position", {20.3, 8, 0}}, {"rope", {{"end", {0, -2.75, 0}}, {"slack", 1}, {"tie_end", {{"to", hung}}}}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.run_for(2.0);
    GIANT_CHECK(f.place(crate).position.y > 4.0 && f.place(hung).position.y > 4.5);
    GIANT_CHECK(f.run("impact", {{"point", {0, 9.3, 0}}, {"radius", 1}, {"impulse", 1e3}}).ok);
    GIANT_CHECK(f.run("impact", {{"point", {20, 5.3, 0}}, {"radius", 1}, {"impulse", 1e3}}).ok);
    double over = 0.0;
    for (int k = 0; k < 600; ++k) {
        f.tick();
        if (k > 60) over = std::max({over, apart(f.end_of(rope, false), f.end_of(rope, true)) - 3.5 * 1.1, apart(f.end_of(holds, false), f.end_of(holds, true)) - 2.75});
    }
    const sim::ScenePhysicsStats s = f.physics.bodies().stats();
    double lowest = 100.0, highest = 0.0; // of the hung kit's pieces
    for (const sim::PiecePose& p : f.physics.bodies().piece_poses().at(hung)) {
        lowest = std::min(lowest, p.at.position.y);
        highest = std::max(highest, p.at.position.y);
    }
    std::printf("    %u pieces loose; the crate at %.2f m, its rope from %.2f m; of the kit that hung one piece at %.2f m, one at %.2f m; at most %.2f m past a rope\n",
                s.loose_pieces, f.place(crate).position.y, f.end_of(rope, false).y, highest, lowest, over);
    GIANT_CHECK(s.loose_pieces == 4 && f.place(crate).position.y < 1.5 && f.end_of(rope, false).y < 2.0);
    GIANT_CHECK(highest > 4.0 && lowest < 1.0 && over < 0.3); // (the piece its rope is tied to still hangs)
}

GIANT_TEST("rope ties: a rope edited every frame goes on holding what hangs from it, whatever is edited") {
    for (const char* const what : {"base_color", "weight", "at"}) {
        TieFixture f;
        const world::EntityId beam = f.make({{"position", {0, 10, 0}}});
        const world::EntityId crate = f.make({{"position", {0, 7, 0}}, {"scale", {0.5, 0.5, 0.5}}, {"body", "dynamic"}});
        const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0, 9.5, 0}}, {"rope", {{"end", {0, -2.25, 0}}, {"tie_start", {{"to", beam}}}, {"tie_end", {{"to", crate}}}}}});
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        // As main has it: the physics first, the ropes' edits seen after.
        const auto frame = [&] {
            f.physics.world().set_tethers(f.ropes->tethers(f.state.scene, f.physics.bodies()));
            f.physics.update(f.state.scene, f.state.scene.untaken_changes(), 1.0 / 60.0);
            const RopeState::Poses* const maps[] = {&f.physics.poses()};
            f.ropes->follow_ties(f.state.scene, maps);
            f.ropes->update(wind(0.0f), f.camera, 1.0 / 60.0);
            f.ropes->follow(f.state.scene, f.state.scene.take_changes());
        };
        for (int k = 0; k < 300; ++k) frame();
        const double hung = f.place(crate).position.y;
        double lowest = hung;
        usize fewest = 1;
        for (int k = 0; k < 120; ++k) {
            const double more = 0.0005 * k;
            const std::string key = what;
            const Json edit = key == "base_color" ? Json{{"base_color", {0.5 + more, 0.4, 0.3}}}
                              : key == "weight"   ? Json{{"rope", {{"weight", 0.3 + more}}}}
                                                  : Json{{"rope", {{"tie_start", {{"at", {more, -0.5, 0}}}}}}};
            Json args = edit;
            args["id"] = rope;
            GIANT_CHECK(f.run("set_entity", args).ok);
            frame();
            fewest = std::min(fewest, f.physics.world().tether_count());
            lowest = std::min(lowest, f.place(crate).position.y);
        }
        std::printf("    %s each frame: hung at %.3f m, lowest %.3f m\n", what, hung, lowest);
        GIANT_CHECK(fewest == 1 && lowest > hung - 0.02);
    }
}

GIANT_TEST("rope ties: stopped, started and smashed again, what hangs from a wall goes by how the wall is now") {
    // A block cut in two (it comes down as its halves), and three far off that come loose with the same blow.
    for (const bool before : {false, true}) {
        TieFixture f;
        (void)f.make({{"shape", "plane"}, {"scale", {100, 1, 100}}});
        world::Kit kit;
        kit.name = "k";
        kit.breakable = true;
        kit.strength = 1.0f;
        const auto add = [&](double x, double y, float size, u32 parent) {
            world::KitPiece p;
            p.shape = world::Shape::cube;
            p.transform.position = {x, y, 0.0};
            p.transform.scale = {size, size, size};
            p.parent = parent;
            kit.pieces.push_back(p);
        };
        add(0.0, 0.5, 1.0f, world::k_no_parent);
        add(-0.25, 0.5, 0.5f, 0);
        add(0.25, 0.5, 0.5f, 0);
        for (const double y : {0.5, 1.5, 2.5}) add(30.0, y, 1.0f, world::k_no_parent);
        f.state.scene.kits.push_back(kit);
        const world::EntityId wall = f.make({{"kit", "k"}, {"position", {0, 8, 0}}});
        const world::EntityId crate = f.make({{"position", {0.3, 5, 0}}, {"scale", {0.5, 0.5, 0.5}}, {"body", "dynamic"}});
        (void)f.make({{"shape", "rope"}, {"position", {0.3, 8, 0}}, {"rope", {{"end", {0, -2.75, 0}}, {"tie_start", {{"to", wall}, {"at", {0.3, 0.3, 0}}}}, {"tie_end", {{"to", crate}}}}}});
        if (before) {
            GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
            f.run_for(1.0);
            GIANT_CHECK(f.run("impact", {{"point", {30, 9.5, 1}}, {"radius", 3}, {"impulse", 2000}}).ok);
            f.run_for(3.0);
            GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
            f.run_for(1.0);
        }
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        f.run_for(1.0);
        const double hung = f.place(crate).position.y;
        GIANT_CHECK(f.run("impact", {{"point", {0, 8.5, 1}}, {"radius", 1.6}, {"impulse", 300}}).ok);
        f.run_for(6.0);
        const double down = f.place(crate).position.y;
        // Put back and stepped by one batch of commands, no frame between: it hangs from the wall as it stands.
        GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 3}}).ok);
        const double again = f.place(crate).position.y;
        std::printf("    %s: hung at %.2f m, smashed %.2f m, put back %.2f m\n", before ? "smashed elsewhere in a run before" : "the first run", hung, down, again);
        GIANT_CHECK(hung > 4.5 && down < 1.0 && again > 4.5);
    }
    // And from what fell itself, made fixed while stopped.
    TieFixture f;
    (void)f.make({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const world::EntityId holder = f.make({{"position", {0, 10, 0}}, {"body", "dynamic"}});
    const world::EntityId crate = f.make({{"position", {0, 7, 0}}, {"scale", {0.5, 0.5, 0.5}}, {"body", "dynamic"}});
    (void)f.make({{"shape", "rope"}, {"position", {0, 9.5, 0}}, {"rope", {{"end", {0, -2.25, 0}}, {"tie_start", {{"to", holder}}}, {"tie_end", {{"to", crate}}}}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.run_for(4.0);
    GIANT_CHECK(f.place(crate).position.y < 1.0);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("set_entity", {{"id", holder}, {"body", "fixed"}}).ok && f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 3}}).ok);
    GIANT_CHECK(f.place(crate).position.y > 6.5);
    // A tie moved along its beam and stepped in the same batch: held where it is tied now.
    TieFixture g;
    const world::EntityId beam = g.make({{"position", {0, 10, 0}}, {"scale", {10, 1, 1}}, {"body", "fixed"}});
    const world::EntityId hung = g.make({{"position", {0, 7, 0}}, {"scale", {0.5, 0.5, 0.5}}, {"body", "dynamic"}});
    const world::EntityId rope = g.make({{"shape", "rope"}, {"position", {0, 9.5, 0}}, {"rope", {{"end", {0, -2.25, 0}}, {"tie_start", {{"to", beam}, {"at", {0, -0.5, 0}}}}, {"tie_end", {{"to", hung}}}}}});
    GIANT_CHECK(g.run("simulate", {{"on", true}}).ok);
    g.run_for(2.0);
    GIANT_CHECK(g.run("set_entity", {{"id", rope}, {"rope", {{"tie_start", {{"at", {0.4, -0.5, 0}}}}}}}).ok && g.run("step_physics", {{"seconds", 20}}).ok);
    std::printf("    its tie moved 4 m along the beam: hangs at %.2f m\n", g.place(hung).position.x);
    GIANT_CHECK(std::abs(g.place(hung).position.x - 4.0) < 0.3);
}

GIANT_TEST("rope ties: a rope is clicked and framed where it hangs, and steps a command runs hold as frames do") {
    TieFixture f;
    const world::EntityId one = f.make({{"position", {10, 5, 0}}});
    const world::EntityId two = f.make({{"position", {13, 5, 0}}});
    const world::EntityId rope = f.make({{"shape", "rope"}, {"rope", {{"end", {3, 0, 0}}, {"tie_start", {{"to", one}}}, {"tie_end", {{"to", two}}}}}});
    f.run_for(3.0);
    const std::vector<Vec3>& points = f.ropes->ropes().find(rope)->points();
    const auto click = [&](double x, double y) {
        const auto hit = pick(f.state.scene, f.meshes.get(), Ray{{x, y, 5.0}, {0.0f, 0.0f, -1.0f}}, 100.0);
        return hit ? hit->entity : world::EntityId{0};
    };
    usize hits = 0;
    for (const Vec3& p : points) hits += click(static_cast<double>(p.x), static_cast<double>(p.y)) == rope ? 1u : 0u;
    std::printf("    %zu of its %zu points clicked\n", hits, points.size());
    GIANT_CHECK(hits * 10 > points.size() * 8);
    for (double y = 0.5; y > -2.0; y -= 0.05) GIANT_CHECK(click(1.0, y) == 0); // (where its settings alone would have it)
    const Reach reach = entity_reach(f.state.scene, f.meshes.get(), *f.state.scene.find(rope));
    GIANT_CHECK(std::abs(reach.centre.x - 11.5) < 0.6 && std::abs(reach.centre.y - 4.2) < 1.0 && reach.radius < 3.0);

    // Hung from what something other than physics moves (a walker, a swing, a cutscene): steps between frames
    // know nothing of that, and leave it where it was.
    const world::EntityId lamp = f.make({{"position", {0, 58, 0}}});
    const world::EntityId crate = f.make({{"position", {15, 55, 0}}, {"scale", {0.5, 0.5, 0.5}}, {"body", "dynamic"}});
    (void)f.make({{"shape", "rope"}, {"position", {0, 58, 0}}, {"rope", {{"end", {0, -3, 0}}, {"tie_start", {{"to", lamp}, {"at", {0, 0, 0}}}}, {"tie_end", {{"to", crate}}}}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    RopeState::Poses elsewhere;
    elsewhere[lamp] = f.state.scene.find(lamp)->transform;
    elsewhere[lamp].position.x = 15.0;
    for (int k = 0; k < 300; ++k) {
        const world::SceneChanges changed = f.state.scene.take_changes();
        f.ropes->follow(f.state.scene, changed);
        f.physics.world().set_tethers(f.ropes->tethers(f.state.scene, f.physics.bodies()));
        f.physics.update(f.state.scene, changed, 1.0 / 60.0);
        const RopeState::Poses* const maps[] = {&f.physics.poses(), &elsewhere};
        f.ropes->follow_ties(f.state.scene, maps);
        f.ropes->update(wind(0.0f), f.camera, 1.0 / 60.0);
    }
    const DVec3 before = f.place(crate).position;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2}}).ok);
    GIANT_CHECK(apart(before, f.place(crate).position) < 0.2);
}

GIANT_TEST("rope ties stress: 1,001 instances of a prefab with a tied rope: unpacked, copied and edited far off in no time, nothing looked up again") {
    TieFixture f;
    world::Entity plain;
    plain.body = world::BodyKind::none;
    world::EntityId last = 0;
    for (int k = 0; k < 20000; ++k) {
        plain.transform.position = {3.0 * (k % 316) + 1000.0, 0.0, 3.0 * (k / 316)};
        last = f.state.scene.add(plain);
    }
    const world::EntityId beam = f.make({{"position", {0, 60, 0}}});
    const world::EntityId rope = f.make({{"shape", "rope"}, {"position", {0, 59.5, 0}}, {"rope", {{"end", {0, -2, 0}}, {"tie_start", {{"to", beam}}}}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "h"}, {"from_entities", {beam, rope}}}).ok);
    std::vector<world::EntityId> ropes{rope};
    for (int k = 0; k < 1000; ++k) ropes.push_back(f.run("place_prefab", {{"name", "h"}, {"position", {k % 40, 60, 9 + k / 40}}}).value["ids"][1].get<world::EntityId>());
    const auto took = [](const auto& does) {
        const giant::test::Work t0;
        does();
        return t0.ms();
    };
    const double copied = took([&] { GIANT_CHECK(f.run("duplicate_entities", {{"ids", ropes}}).ok); });
    GIANT_CHECK(f.commands.undo());
    const double unpacked = took([&] { GIANT_CHECK(f.run("delete_prefab", {{"name", "h"}, {"unpack", true}}).ok); });
    for (const world::EntityId id : ropes) {
        const world::RopeTie& tie = f.state.scene.find(id)->rope.tie_start;
        GIANT_CHECK(tie.part == 0 && tie.to != 0 && f.state.scene.find(tie.to) != nullptr);
    }
    GIANT_CHECK(f.commands.undo());
    const RopeState::Poses* const maps[] = {&f.physics.poses()};
    double each = 0.0;
    for (int k = 0; k < 120; ++k) {
        f.state.scene.modify(last)->transform.position.y += 0.01;
        const world::SceneChanges changed = f.state.scene.take_changes();
        f.ropes->follow(f.state.scene, changed);
        const double ms = took([&] {
            (void)f.ropes->tethers(f.state.scene, f.physics.bodies());
            f.ropes->follow_ties(f.state.scene, maps);
        });
        if (k >= 20) each += ms / 100.0;
    }
    std::printf("    copied in %.0f ms, unpacked in %.0f ms; %.3f ms a frame with something far off edited\n", copied, unpacked, each);
#ifdef NDEBUG
    GIANT_CHECK(copied < 1000.0 && unpacked < 1000.0 && each < 1.0);
#endif
}

GIANT_TEST("rope ties stress: a yard of crates on ropes edited, copied, deleted, retied, undone and restarted at random: all held within their ropes, no ties left on what is gone, nothing flung") {
    TieFixture f;
    std::mt19937 rng(static_cast<u32>(std::strtoul(environment_path("GIANT_TIE_SEED").string().c_str(), nullptr, 10)) + 5u);
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    (void)f.make({{"shape", "plane"}, {"scale", {200, 1, 200}}});
    // One by itself beside the yard, never edited (made first: no undo gets back to it): a yard may well end with
    // none alone on its rope.
    const world::EntityId beam = f.make({{"shape", "cube"}, {"position", {80, 12, 0}}, {"body", "fixed"}});
    const world::EntityId crate = f.make({{"shape", "cube"}, {"position", {80.6, 10, 0.4}}, {"body", "dynamic"}});
    const world::EntityId alone = f.make({{"shape", "rope"}, {"position", {80, 11.5, 0}},
                                          {"rope", {{"end", {0.6, -1, 0.4}}, {"slack", 1.5}, {"hold_end", true}, {"tie_start", {{"to", beam}}}, {"tie_end", {{"to", crate}, {"at", {0, 0.5, 0}}}}}}});
    std::vector<world::EntityId> things, ropes;
    const auto thing = [&](bool falls) {
        things.push_back(f.make({{"shape", rng() % 4 == 0 ? "sphere" : "cube"}, {"position", {20 * unit() - 10, 1 + 8 * unit(), 20 * unit() - 10}},
                                 {"scale", {0.4 + unit(), 0.4 + unit(), 0.4 + unit()}}, {"body", falls ? "dynamic" : "fixed"}}));
    };
    for (int k = 0; k < 30; ++k) thing(k % 3 != 0);
    const auto any = [&](const std::vector<world::EntityId>& of) { return of[rng() % of.size()]; };
    const auto rope = [&] {
        Json r = {{"end", {4 * unit() - 2, -1 - 3 * unit(), 4 * unit() - 2}}, {"slack", 1.0 + unit()}, {"hold_end", rng() % 2 == 0}};
        r["tie_start"] = {{"to", any(things)}};
        r["tie_end"] = {{"to", any(things)}, {"at", {0, 0.5, 0}}};
        ropes.push_back(f.make({{"shape", "rope"}, {"position", {20 * unit() - 10, 4 + 5 * unit(), 20 * unit() - 10}}, {"rope", r}}));
    };
    for (int k = 0; k < 24; ++k) rope();
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const auto prune = [&] {
        std::erase_if(things, [&](world::EntityId id) { return f.state.scene.find(id) == nullptr; });
        std::erase_if(ropes, [&](world::EntityId id) { return f.state.scene.find(id) == nullptr; });
    };
#ifdef NDEBUG
    constexpr int k_frames = 6300;
#else
    constexpr int k_frames = 900;
#endif
    double fastest = 0.0, off = 0.0, ms = 0.0, slowest = 0.0;
    int settled = 0; // frames since the last edit
    double over = 0.0;
    usize looked = 0;
    usize most_tethers = 0;
    std::vector<world::EntityId> looking;
    for (int k = 0; k < k_frames; ++k) {
        ++settled;
        if (k % 900 < 300 && rng() % 6 == 0) {
            settled = 0;
            switch (rng() % 9) {
            case 0: (void)f.run("set_entity", {{"id", any(things)}, {"position", {20 * unit() - 10, 1 + 8 * unit(), 20 * unit() - 10}}}); break;
            case 1: (void)f.run("duplicate_entities", {{"ids", {any(ropes), any(things), any(things)}}, {"offset", {unit(), 0, unit()}}}); break;
            case 2:
                if (things.size() > 12) (void)f.run("delete_entities", {{"ids", {any(things)}}});
                break;
            case 3: (void)f.run("set_entity", {{"id", any(ropes)}, {"rope", {{rng() % 2 ? "tie_start" : "tie_end", {{"to", any(things)}}}}}}); break;
            case 4: (void)f.run("set_entity", {{"id", any(ropes)}, {"rope", {{rng() % 2 ? "tie_start" : "tie_end", nullptr}}}}); break;
            case 5: (void)f.commands.undo(); break;
            case 6: (void)f.run("set_entity", {{"id", any(things)}, {"body", rng() % 2 ? "dynamic" : "fixed"}}); break;
            case 7:
                (void)f.run("simulate", {{"on", false}});
                (void)f.run("simulate", {{"on", true}});
                break;
            default:
                if (things.size() < 40) thing(true);
                if (ropes.size() < 30) rope();
                break;
            }
            prune();
            if (ropes.empty()) rope();
        }
        const giant::test::Work t0;
        f.tick();
        const double took = t0.ms();
        ms += took;
        slowest = std::max(slowest, took);
        most_tethers = std::max(most_tethers, f.physics.world().tether_count());
        for (const world::EntityId id : things) {
            if (const auto body = f.physics.bodies().body_of(id); body != sim::k_no_body) {
                if (const auto s = f.physics.world().state(body)) fastest = std::max(fastest, static_cast<double>(length(s->linear_velocity)));
            }
        }
        if (settled < 560) continue;
        // (Long let alone: every rope's ends are where they are tied, and what can be had is had.)
        looking = ropes;
        looking.push_back(alone);
        for (const world::EntityId id : looking) {
            const world::Entity& e = *f.state.scene.find(id);
            const std::array<world::EntityId, 2> to = f.ropes->tied_to(id);
            const world::RopeTie ties[2] = {e.rope.tie_start, e.rope.tie_end};
            bool falls = false;
            DVec3 at[2];
            for (u32 n = 0; n < 2; ++n) {
                if (to[n] == 0) continue;
                GIANT_CHECK(f.state.scene.find(to[n]) != nullptr);
                falls = falls || f.state.scene.find(to[n])->body == world::BodyKind::dynamic;
                at[n] = f.on(to[n], ties[n].at);
                off = std::max(off, apart(f.end_of(id, n == 1), at[n]));
            }
            // One falling thing on this rope alone, its other end on something fixed: within its rope. (One
            // pulled two ways by two ropes may well not be.)
            const u32 low = f.state.scene.find(to[0] != 0 ? to[0] : id)->body == world::BodyKind::dynamic ? 0u : 1u;
            if (to[0] == 0 || to[1] == 0 || !falls || f.state.scene.find(to[1 - low])->body == world::BodyKind::dynamic) continue;
            usize ropes_on = 0;
            for (const world::Entity& other : f.state.scene.entities()) {
                if (other.shape != world::Shape::rope) continue;
                const std::array<world::EntityId, 2> ends = f.ropes->tied_to(other.id);
                ropes_on += (ends[0] == to[low] ? 1u : 0u) + (ends[1] == to[low] ? 1u : 0u);
            }
            if (ropes_on != 1) continue;
            // (Nor is one that lies against something on the way there.)
            const DVec3 way = at[1 - low] - at[low];
            const double far_off = apart(at[0], at[1]);
            const sim::BodyId held = f.physics.bodies().body_of(to[low]);
            sim::PhysicsWorld::RayFilter others;
            others.accept = [held](sim::BodyId b, u64) { return b != held; };
            if (far_off > 0.01 && f.physics.world().raycast(at[low], Vec3{static_cast<f32>(way.x / far_off), static_cast<f32>(way.y / far_off), static_cast<f32>(way.z / far_off)}, std::min(1.2, 0.5 * far_off), others)) continue;
            ++looked;
            over = std::max(over, apart(at[0], at[1]) - static_cast<double>(sim::rope_length(e.rope)));
        }
    }
    std::printf("    %zu things, %zu ropes, %zu tethers at most: %.1f m/s, ends at most %.2f m off, one alone %.2f m past its rope (%zu looks); %.3f ms a frame, slowest %.2f\n",
                things.size(), ropes.size(), most_tethers, fastest, off, over, looked, ms / k_frames, slowest);
    GIANT_CHECK(fastest < 80.0 && off < 0.3 && looked > 0 && over < 0.3);
}
