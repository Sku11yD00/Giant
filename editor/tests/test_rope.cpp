// Rope entities: made from commands, drawn as their own skinned meshes once
// loaded (a rope's tube or a chain's links), remade when their form changes,
// gone when hidden; pushed by command; picked along their hang; never kit
// pieces.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/rope_state.h"
#include "../src/scene_render.h"
#include "../src/viewport_pick.h"

#include "giant/sim/hit_shapes.h"
#include "giant_test.h"

#include "giant/geometry/clusters.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <cmath>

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
    // The longest and thinnest, and the shortest and thickest, stay within the caps.
    s.end = {world::k_max_rope_span, 0.0f, 0.0f};
    s.slack = 3.0f;
    s.thickness = 0.005f;
    for (const world::RopeLook look : {world::RopeLook::rope, world::RopeLook::chain}) {
        s.look = look;
        const sim::Ropes::Line longest(s, {0.0f, -1.0f, 0.0f});
        const geometry::SkinnedTriangleMesh m = rope_mesh(longest);
        check_mesh(m, longest);
        GIANT_CHECK(m.mesh.vertices.size() < 40000);
    }
    s.end = {0.05f, 0.0f, 0.0f};
    s.slack = 1.0f;
    s.thickness = 0.5f;
    for (const world::RopeLook look : {world::RopeLook::rope, world::RopeLook::chain}) {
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
