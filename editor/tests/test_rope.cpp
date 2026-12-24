// Rope entities: made from commands, drawn as their own skinned meshes once
// loaded (a rope's tube or a chain's links), remade when their form changes,
// gone when hidden; pushed by command; picked along their hang; never kit
// pieces.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/rope_state.h"
#include "../src/scene_render.h"
#include "../src/viewport_pick.h"

#include "giant/core/text_files.h"
#include "giant/sim/hit_shapes.h"
#include "giant_test.h"

#include "giant/geometry/clusters.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <cmath>
#include <cstdlib>
#include <string>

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

namespace {

// How deep (metres) the world point `p` is in a piece of `kit` as `placed` (evenly scaled) draws it, worked out
// from the placement inward, piece by piece (not as the ropes are told): 0 outside them all. `down`: pieces not standing.
float deep_in_kit(const world::Kit& kit, const world::Transform& placed, const DVec3& p, const std::vector<u32>& down = {}) {
    const float s = placed.scale.x;
    const DVec3 d = p - placed.position;
    const Vec3 v = rotate(conjugate(placed.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)}) * (1.0f / s);
    float deepest = 0.0f;
    for (u32 i = 0; i < static_cast<u32>(kit.pieces.size()); ++i) {
        const world::KitPiece& piece = kit.pieces[i];
        if (std::find(down.begin(), down.end(), i) != down.end()) continue;
        const Vec3 at{static_cast<float>(piece.transform.position.x), static_cast<float>(piece.transform.position.y), static_cast<float>(piece.transform.position.z)};
        const Vec3 w = rotate(conjugate(piece.transform.rotation), v - at);
        const Vec3 size = piece.transform.scale;
        float in = 0.0f;
        if (piece.shape == world::Shape::cube) {
            in = std::min({0.5f * size.x - std::fabs(w.x), 0.5f * size.y - std::fabs(w.y), 0.5f * size.z - std::fabs(w.z)}) * s;
        } else if (piece.shape == world::Shape::plane) {
            // (Its slab is half a metre thick whatever the placement's size.)
            in = std::min({0.5f * size.x * s - std::fabs(w.x) * s, 0.5f * size.z * s - std::fabs(w.z) * s, -w.y * s, 0.5f + w.y * s});
        } else if (piece.shape == world::Shape::sphere && size.x == size.y && size.y == size.z) {
            in = (0.5f * size.x - length(w)) * s;
        }
        deepest = std::max(deepest, in);
    }
    return deepest;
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
    piece(world::Shape::cube, {0.0f, 1.25f, -2.0f}, {4.0f, 2.5f, 0.2f});
    piece(world::Shape::cube, {0.0f, 1.25f, 2.0f}, {4.0f, 2.5f, 0.2f});
    const float lean = degrees_to_radians(pitch), run = 1.25f / std::cos(lean), rise = 1.25f * std::tan(lean);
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

// The deepest any point of the rope entity `id` lies in the kit as placed.
float rope_in_kit(const Fixture& f, world::EntityId id, const world::Kit& kit, const world::Transform& placed, const std::vector<u32>& down = {}) {
    const sim::Ropes::Line* line = f.ropes->ropes().find(id);
    const world::Entity* e = f.state.scene.find(id);
    if (line == nullptr || e == nullptr) return 1.0e9f;
    float deepest = 0.0f;
    for (const Vec3& p : line->points()) {
        const Vec3 w = rotate(e->transform.rotation, p);
        deepest = std::max(deepest, deep_in_kit(kit, placed, e->transform.position + DVec3{static_cast<double>(w.x), static_cast<double>(w.y), static_cast<double>(w.z)}, down));
    }
    return deepest;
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
    GIANT_CHECK(f.ropes->ropes().find(over)->touching() >= 8);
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
    GIANT_CHECK(frames < 4000 && lowest(over) < 3.0f && rope_in_kit(f, over, whole, home.transform, {k_house_roof_a, k_house_roof_b}) < 0.002f);
    // Put back whole (the play stopped): the roof is there again, and lifts what lay where it stands.
    loose.clear();
    f.frame_step();
    GIANT_CHECK(f.ropes->ropes().solid_count() == k_house_solids + 1);
    frames = rest(4000);
    GIANT_CHECK(frames < 4000 && rope_in_kit(f, over, whole, home.transform) < 0.002f);
    // The kit itself changed (a steeper roof for every placement): seen without any entity changing.
    scene.kits[0] = house("house", 50.0f);
    f.frame_step();
    GIANT_CHECK(!f.ropes->ropes().find(over)->asleep());
    frames = rest(4000);
    std::printf("    a steeper roof: at rest after %d frames, %.4f m in a piece at most\n", frames, static_cast<double>(rope_in_kit(f, over, scene.kits[0], home.transform)));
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

// A town: houses of four kits on a grid, each turned and sized its own way, a line strung over each one's roof
// every which way and loose ropes hung by them; as they settle roofs come loose, a kit is changed under its
// placements, houses are moved and taken away. At the end every line is at rest and none is in a piece that stands.
GIANT_TEST("rope stress: lines strung over a town of kit houses, as roofs come loose and kits and houses change; none ends in a piece") {
    Fixture f;
    world::Scene& scene = f.state.scene;
#ifdef NDEBUG
    constexpr int k_side = 7; // 49 houses, 61 lines (over the budget: they take turns)
#else
    constexpr int k_side = 3;
#endif
    const float pitches[4] = {20.0f, 30.0f, 40.0f, 52.0f};
    const char* names[4] = {"house a", "house b", "house c", "house d"};
    for (int k = 0; k < 4; ++k) scene.kits.push_back(house(names[k], pitches[k]));
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.scale = {400.0f, 1.0f, 400.0f};
    scene.add(ground);
    u32 seed = 90210;
    if (const std::string asked = giant::environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seed = static_cast<u32>(std::atoi(asked.c_str()));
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
        bool moved = false;
    };
    std::vector<Home> homes;
    const auto string_over = [&](const Home& h) {
        // From one side to the other through the air well over the ridge, turned any way about the house.
        const Quat turn = quat_from_axis_angle({0, 1, 0}, unit() * 6.2831853f);
        const float reach = (5.5f + 2.0f * unit()) * h.at.scale.x, up = (5.6f + unit()) * h.at.scale.x + 0.5f;
        const Vec3 way = rotate(turn, Vec3{1.0f, 0.0f, 0.0f});
        world::Entity e;
        e.shape = world::Shape::rope;
        e.transform.position = h.at.position + DVec3{static_cast<double>(-way.x * reach), static_cast<double>(up), static_cast<double>(-way.z * reach)};
        e.rope.end = way * (2.0f * reach) + Vec3{0.0f, (unit() - 0.5f) * 1.5f, 0.0f};
        e.rope.hold_end = true;
        e.rope.slack = 1.1f + 0.35f * unit();
        e.rope.thickness = 0.02f + 0.08f * unit();
        e.rope.look = unit() < 0.3f ? world::RopeLook::chain : world::RopeLook::rope;
        return scene.add(e);
    };
    for (int z = 0; z < k_side; ++z) {
        for (int x = 0; x < k_side; ++x) {
            Home h;
            h.kit = static_cast<u32>(unit() * 3.999f);
            h.at.position = {(x - (k_side - 1) * 0.5) * 16.0 + static_cast<double>(unit()), 0.0, (z - (k_side - 1) * 0.5) * 16.0 + 6.0 + static_cast<double>(unit())};
            h.at.rotation = quat_from_axis_angle({0, 1, 0}, unit() * 6.2831853f);
            const float size = 0.7f + 0.8f * unit();
            h.at.scale = {size, size, size};
            world::Entity e;
            e.shape = world::Shape::kit;
            e.kit = names[h.kit];
            e.transform = h.at;
            h.id = scene.add(e);
            h.line = string_over(h);
            homes.push_back(h);
        }
    }
    // Lines strung low over the open ground between the houses, with slack to lie on it (the ground a plane).
    std::vector<world::EntityId> hung;
    for (usize k = 0; k < homes.size(); k += 4) {
        world::Entity e;
        e.shape = world::Shape::rope;
        e.transform.position = homes[k].at.position + DVec3{8.0 - 2.0, 0.3 + static_cast<double>(unit()) * 0.4, 8.0};
        e.rope.end = {3.0f + unit(), 0.0f, unit() - 0.5f};
        e.rope.hold_end = true;
        e.rope.slack = 1.2f + 0.3f * unit();
        hung.push_back(scene.add(e));
    }
    std::unordered_map<world::EntityId, std::vector<sim::PiecePose>> loose;
    f.ropes->set_loose(&loose);
    usize expected = 0;
    const auto count = [&] {
        expected = 1;
        for (const Home& h : homes) {
            if (h.gone) continue;
            u32 pieces = 0;
            for (u32 i = 0; i < static_cast<u32>(scene.kits[h.kit].pieces.size()); ++i) {
                const world::KitPiece& p = scene.kits[h.kit].pieces[i];
                const bool keeps = p.shape == world::Shape::cube || p.shape == world::Shape::plane ||
                                   (p.shape == world::Shape::sphere && p.transform.scale.x == p.transform.scale.y);
                if (keeps && std::find(h.down.begin(), h.down.end(), i) == h.down.end()) ++pieces;
            }
            expected += pieces;
        }
        return f.ropes->ropes().solid_count() == expected;
    };
    // The worst any line is in a standing piece of any house near it, and how many lines are in one at all.
    struct In {
        float deepest = 0.0f;
        u32 lines = 0;
        u32 awake = 0;
        u32 on_roofs = 0; // lines over a house that still has its roof, lying against something
        u32 roofed = 0;   // of how many
    };
    bool tell = false;
    const auto look = [&] {
        In in;
        const auto one = [&](world::EntityId id) {
            const sim::Ropes::Line* line = f.ropes->ropes().find(id);
            const world::Entity* e = scene.find(id);
            if (line == nullptr || e == nullptr) return;
            in.awake += line->asleep() ? 0u : 1u;
            float worst = 0.0f;
            for (const Vec3& p : line->points()) worst = std::max(worst, -(static_cast<float>(e->transform.position.y) + p.y)); // (under the ground)
            for (const Home& h : homes) {
                if (h.gone) continue;
                const DVec3 d = h.at.position - e->transform.position;
                if (d.x * d.x + d.z * d.z > 40.0 * 40.0) continue;
                worst = std::max(worst, rope_in_kit(f, id, scene.kits[h.kit], h.at, h.down));
            }
            in.deepest = std::max(in.deepest, worst);
            in.lines += worst > 0.005f ? 1u : 0u;
            if (worst > 0.005f && tell) std::printf("      line %llu: %.3f m in, threaded %u, asleep %d, held %d, solids %u\n", static_cast<unsigned long long>(id), static_cast<double>(worst), line->threaded(), line->asleep() ? 1 : 0, e->rope.hold_end ? 1 : 0, line->solids());
        };
        for (const Home& h : homes) {
            one(h.line);
            if (h.gone || !h.down.empty() || h.moved) continue;
            ++in.roofed;
            in.on_roofs += f.ropes->ropes().find(h.line)->touching() >= 1 ? 1u : 0u; // (over a ridge it lies on a point or two)
        }
        for (const world::EntityId id : hung) one(id);
        return in;
    };
    const auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) f.frame_step();
    };
    run(2);
    GIANT_CHECK(count());
    const sim::RopeStats first = f.ropes->ropes().stats();
    std::printf("    %zu houses, %zu solids, %u lines: %u moved in the first frames, %u waited for a turn\n", homes.size(), expected, first.lines, first.simulated,
                first.waiting);
    run(600);
    // Roofs come loose off every third house, a slab at a time.
    for (usize k = 0; k < homes.size(); k += 3) {
        homes[k].down.push_back(k_house_roof_a);
        loose[homes[k].id].push_back({k_house_roof_a, {}});
    }
    run(40);
    GIANT_CHECK(count());
    for (usize k = 0; k < homes.size(); k += 3) {
        homes[k].down.push_back(k_house_roof_b);
        loose[homes[k].id].push_back({k_house_roof_b, {}});
    }
    run(300);
    GIANT_CHECK(count());
    // A kit changed under its placements: every "house b" gets a steeper roof, up into what lay on the old one.
    scene.kits[1] = house(names[1], 58.0f);
    run(300);
    GIANT_CHECK(count());
    // Houses moved (with their lines left where they were strung), turned, sized anew; some taken away; some
    // put back whole.
    for (usize k = 1; k < homes.size(); k += 5) {
        Home& h = homes[k];
        h.at.rotation = quat_from_axis_angle({0, 1, 0}, unit() * 6.2831853f);
        const float size = h.at.scale.x * (0.85f + 0.3f * unit());
        h.at.scale = {size, size, size};
        h.at.position.x += static_cast<double>(unit() - 0.5f);
        h.moved = true; // (its line may no longer lie over it)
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
    run(2);
    GIANT_CHECK(count());
    // They come to rest, in calm air, each in its turn.
    int frames = 0;
    In in = look();
    for (; frames < 12000 && in.awake > 0; frames += 120) {
        run(120);
        in = look();
    }
    { tell = true; (void)look(); tell = false; }
    const sim::RopeStats last = f.ropes->ropes().stats();
    std::printf("    after it all: %u lines in a standing piece (deepest %.4f m), %u still awake after %d more frames; %u of %u lines over whole roofs lie on them; %zu solids\n",
                in.lines, static_cast<double>(in.deepest), in.awake, frames, in.on_roofs, in.roofed, expected);
    GIANT_CHECK(count() && in.awake == 0 && last.simulated == 0);
    GIANT_CHECK(in.lines == 0 && in.deepest < 0.005f);
    // (The lines met the houses: nearly every one over a whole roof lies on it. A short one may hang clear.)
    GIANT_CHECK(in.roofed >= 3 && in.on_roofs * 10 >= in.roofed * 7);
    f.ropes->set_loose(nullptr);
}
