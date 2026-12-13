// Growth: entities grown on screen with `grow` while simulating are drawn at
// their size where everything else puts them, by the same share each
// moment; stopping the simulation puts them back.
#include "../src/editor_commands.h"
#include "../src/growth_pulse.h"
#include "../src/growth_state.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/scene_render.h"

#include "giant_test.h"

#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    PhysicsState physics;
    GrowthState growth;
    GrowthPulses pulses;
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        state.physics = &physics;
        state.growth = &growth;
        state.pulses = &pulses;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_growth_commands(commands, state);
        connect_growth(state);
    }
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
    world::EntityId person(double x, double z) {
        return create({{"shape", "cube"}, {"position", {x, 0.0, z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
    }
};

bool near(double a, double b, double by = 1e-4) { return std::fabs(a - b) <= by * std::max(1.0, std::fabs(b)); }
bool has(const std::vector<world::EntityId>& ids, world::EntityId id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }

} // namespace

GIANT_TEST("growth: a spurt goes by the same share each moment, eased, and ends where it was sent") {
    // Evenly in the size's logarithm: half way from 1 to 100 is 10.
    GIANT_CHECK(near(GrowthState::size_at(1.0f, 100.0f, 5.0, 10.0, true), 10.0));
    GIANT_CHECK(near(GrowthState::size_at(1.0f, 100.0f, 5.0, 10.0, false), 10.0)); // (eased: the same at the middle)
    GIANT_CHECK(GrowthState::size_at(1.0f, 100.0f, 1.0, 10.0, false) < GrowthState::size_at(1.0f, 100.0f, 1.0, 10.0, true));
    GIANT_CHECK(GrowthState::size_at(1.0f, 100.0f, 9.0, 10.0, false) > GrowthState::size_at(1.0f, 100.0f, 9.0, 10.0, true));
    GIANT_CHECK(GrowthState::size_at(2.0f, 8.0f, 0.0, 4.0, false) == 2.0f && GrowthState::size_at(2.0f, 8.0f, 4.0, 4.0, false) == 8.0f);
    GIANT_CHECK(GrowthState::size_at(2.0f, 8.0f, 9.0, 4.0, false) == 8.0f && GrowthState::size_at(2.0f, 8.0f, 0.0, 0.0, false) == 8.0f);
    GIANT_CHECK(near(GrowthState::size_at(8.0f, 2.0f, 1.0, 2.0, true), 4.0)); // shrinking
    // Never out of range, whatever it is given.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(GrowthState::size_at(nan, 4.0f, 1.0, 2.0, true) == 2.0f); // (from 1)
    GIANT_CHECK(GrowthState::size_at(1.0f, 1.0e9f, 2.0, 2.0, true) == GrowthState::k_most_size);
    GIANT_CHECK(GrowthState::size_at(1.0f, 0.0f, 2.0, 2.0, true) == GrowthState::k_least_size);
    GIANT_CHECK(GrowthState::size_at(1.0f, 4.0f, std::numeric_limits<double>::quiet_NaN(), 2.0, true) == 4.0f);
}

GIANT_TEST("growth: grow draws an entity at its size while simulating, and stopping puts it back") {
    Fixture f;
    const world::EntityId a = f.person(0.0, 0.0);
    const world::EntityId b = f.person(5.0, 0.0);
    GIANT_CHECK(!f.run("grow", {{"id", a}, {"size", 4.0}}).ok); // not simulating
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(!f.run("grow", {{"id", a}}).ok && !f.run("grow", {{"id", a}, {"size", 2.0}, {"by", 2.0}}).ok);
    GIANT_CHECK(!f.run("grow", {{"id", 999999}, {"size", 2.0}}).ok);
    GIANT_CHECK(!f.run("grow", {{"id", a}, {"by", 0.001}}).ok); // under a hundredth of the scene's
    const auto grown = f.run("grow", {{"id", a}, {"size", 4.0}, {"seconds", 2.0}, {"linear", true}});
    GIANT_CHECK(grown.ok && grown.value["growing"].get<bool>() && grown.value["size"].get<float>() == 1.0f &&
                grown.value["to"].get<float>() == 4.0f);
    // Not drawn elsewhere until it has a size of its own... and then where the scene has it, larger.
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(f.growth.poses().contains(a) && !f.growth.poses().contains(b));
    (void)f.growth.take_moved();
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0}}).ok);
    GIANT_CHECK(near(f.growth.size(a), 2.0, 1e-3) && f.growth.size(b) == 1.0f);
    const u64 serial = f.growth.serial();
    f.growth.place(f.state.scene, {}, nullptr);
    {
        const world::Transform& t = f.growth.poses().at(a);
        GIANT_CHECK(near(t.scale.x, 1.0, 1e-3) && near(t.scale.y, 3.6, 1e-3) && t.position == f.state.scene.find(a)->transform.position);
        const std::vector<world::EntityId> moved = f.growth.take_moved();
        GIANT_CHECK(has(moved, a) && !has(moved, b));
    }
    // Still: nothing moved.
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(f.growth.take_moved().empty() && f.growth.serial() == serial);
    // On top of where another pose has it (a walker's, a body's).
    {
        GrowthState::DrawnPoses walking;
        world::Transform there = f.state.scene.find(a)->transform;
        there.position = {7.0, 0.0, 3.0};
        walking[a] = there;
        GrowthState::DrawnPoses none;
        f.growth.place(f.state.scene, {&none, &walking}, nullptr);
        const world::Transform& t = f.growth.poses().at(a);
        GIANT_CHECK(t.position == there.position && near(t.scale.y, 3.6, 1e-3) && has(f.growth.take_moved(), a));
        // A ragdoll's is left to it.
        f.growth.place(f.state.scene, {}, &walking);
        GIANT_CHECK(!f.growth.poses().contains(a) && has(f.growth.take_moved(), a));
        f.growth.place(f.state.scene, {}, nullptr);
        (void)f.growth.take_moved();
    }
    // To its end, and no further.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.5}}).ok);
    const auto got = f.run("get_growth", {{"id", a}});
    GIANT_CHECK(got.ok && got.value["growing"].size() == 1 && got.value["growing"][0]["size"].get<float>() == 4.0f &&
                !got.value["growing"][0]["growing"].get<bool>() && near(got.value["growing"][0]["scale"][1].get<double>(), 7.2));
    GIANT_CHECK(f.run("get_growth").value["growing"].size() == 1 && f.run("get_growth", {{"id", b}}).value["growing"][0]["size"] == 1.0f);
    // By: from the size it has. Sent again while growing: on from where it is.
    GIANT_CHECK(f.run("grow", {{"id", a}, {"by", 0.5}, {"seconds", 2.0}, {"linear", true}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0}}).ok);
    GIANT_CHECK(near(f.growth.size(a), 4.0 / std::sqrt(2.0), 1e-3));
    const auto again = f.run("grow", {{"id", a}, {"size", 8.0}, {"seconds", 4.0}});
    GIANT_CHECK(again.ok && near(again.value["from"].get<double>(), 4.0 / std::sqrt(2.0), 1e-3));
    // Stopped: it stays the size it has.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2.0}}).ok);
    const float held = f.growth.size(a);
    GIANT_CHECK(held > 2.9f && held < 8.0f && f.run("stop_growth", {{"id", a}}).value["stopped"].size() == 1);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0}}).ok && f.growth.size(a) == held);
    GIANT_CHECK(f.run("stop_growth", {{"id", a}}).value["stopped"].empty() && !f.run("stop_growth", {{"id", b}}).ok);
    // Reset: the scene's size at once, and no longer of the growing (paused or not).
    GIANT_CHECK(f.run("grow", {{"id", b}, {"size", 0.5}, {"seconds", 0.0}}).ok && f.growth.size(b) == 0.5f);
    GIANT_CHECK(f.run("stop_growth", {{"reset", true}}).value["stopped"].size() == 2 && f.growth.growing().empty());
    GIANT_CHECK(f.run("grow", {{"id", b}, {"size", 2.0}, {"seconds", 0.0}}).ok && f.growth.growing().size() == 1);
    const auto own = f.run("grow", {{"id", b}, {"size", 1.0}, {"seconds", 0.0}}); // its own size at once: let go of
    GIANT_CHECK(own.ok && own.value["size"] == 1.0f && f.growth.growing().empty() && f.run("get_growth").value["growing"].empty());
    // A mirror is refused.
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"mirror", {{"on", true}}}}).ok && !f.run("grow", {{"id", b}, {"size", 2.0}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"mirror", {{"on", false}}}}).ok);
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(f.growth.poses().empty() && has(f.growth.take_moved(), a));
    // The scene never changed, and nothing is undone.
    GIANT_CHECK(f.state.scene.find(a)->transform.scale.y == 1.8f);
    // Stopping the simulation puts everything back.
    GIANT_CHECK(f.run("grow", {{"id", a}, {"size", 50.0}, {"seconds", 0.0}}).ok);
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(near(f.growth.poses().at(a).scale.y, 90.0));
    (void)f.growth.take_moved();
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.growth.update(f.state.scene, f.physics.simulating(), f.physics.runs(), 0.016);
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(f.growth.growing().empty() && f.growth.poses().empty() && has(f.growth.take_moved(), a));
    // Stopped and started again with no frame between: back all the same (another run of it).
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("grow", {{"id", a}, {"size", 5.0}, {"seconds", 0.0}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("simulate", {{"on", true}}).ok);
    f.growth.update(f.state.scene, f.physics.simulating(), f.physics.runs(), 0.016);
    GIANT_CHECK(f.growth.growing().empty());
    // Time adds up over the frames as over one step.
    GIANT_CHECK(f.run("grow", {{"id", a}, {"size", 300.0}, {"seconds", 10.0}}).ok);
    for (int i = 0; i < 300; ++i) f.growth.update(f.state.scene, true, f.physics.runs(), 1.0 / 60.0);
    GIANT_CHECK(near(f.growth.size(a), std::sqrt(300.0), 1e-3));
    for (int i = 0; i < 301; ++i) f.growth.update(f.state.scene, true, f.physics.runs(), 1.0 / 60.0);
    GIANT_CHECK(f.growth.size(a) == 300.0f && !f.growth.find(a)->growing());
}

GIANT_TEST("growth: no more than its share grow, a cloth never, and an entity gone is let go") {
    Fixture f;
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const world::EntityId a = f.person(0.0, 0.0);
    GIANT_CHECK(f.run("grow", {{"id", a}, {"size", 3.0}, {"seconds", 0.0}}).ok);
    f.growth.place(f.state.scene, {}, nullptr);
    (void)f.growth.take_moved();
    GIANT_CHECK(f.run("delete_entities", {{"ids", {a}}}).ok);
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(f.growth.poses().empty());
    // (Its size is kept for when it is back: an undo, a cell streamed in again.)
    GIANT_CHECK(f.run("undo").ok);
    f.growth.place(f.state.scene, {}, nullptr);
    GIANT_CHECK(f.growth.poses().contains(a) && near(f.growth.poses().at(a).scale.y, 5.4));
    // (One gone can be let go of meanwhile.)
    {
        const world::EntityId gone = f.person(9.0, 9.0);
        GIANT_CHECK(f.run("grow", {{"id", gone}, {"size", 2.0}, {"seconds", 0.0}}).ok && f.run("delete_entities", {{"ids", {gone}}}).ok);
        GIANT_CHECK(f.run("get_growth").value["growing"].size() == 2); // (a too)
        GIANT_CHECK(f.run("stop_growth", {{"id", gone}, {"reset", true}}).value["stopped"].size() == 1 && f.growth.find(gone) == nullptr);
    }
    // As a game save had one, part way through its spurt.
    GrowthState::Growth saved;
    saved.size = 2.0f;
    saved.from = 1.0f;
    saved.to = 4.0f;
    saved.seconds = 2.0;
    saved.elapsed = 1.0;
    saved.linear = true;
    const world::EntityId b = f.person(4.0, 0.0);
    (void)f.growth.restore(f.state.scene, f.physics.runs(), b, saved);
    GIANT_CHECK(f.growth.size(b) == 2.0f && f.growth.find(b)->growing());
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.1}}).ok && f.growth.size(b) == 4.0f);
    saved.size = std::numeric_limits<float>::infinity();
    saved.seconds = -1.0;
    (void)f.growth.restore(f.state.scene, f.physics.runs(), b, saved);
    GIANT_CHECK(f.growth.size(b) == 1.0f && !f.growth.find(b)->growing());
    // Seen from as far as its size takes it, in the cell the scene keeps it in; one whose cell
    // streamed out keeps what it had; one let go has none.
    {
        const GrowthState::SeenFrom by_height = [](const world::Entity& e) -> std::optional<float> {
            return e.name == "unknown" ? std::nullopt : std::optional<float>(100.0f * e.transform.scale.y);
        };
        GIANT_CHECK(f.growth.grow(f.state.scene, a, 3.0f, 0.0).empty()); // 180 * 3 = 540 m: under the least
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).empty());
        GIANT_CHECK(f.growth.grow(f.state.scene, a, 10.0f, 0.0).empty());
        const world::CellCoord cell = world::cell_of(f.state.scene.find(a)->transform.position);
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).size() == 1);
        // (Up to the next 256 m: it changes now and then as it grows, not every frame.)
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).at(cell) == 2048.0f);
        GIANT_CHECK(f.growth.grow(f.state.scene, a, 10.5f, 0.0).empty());
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).at(cell) == 2048.0f);
        GIANT_CHECK(f.growth.seen_of(a) != nullptr && f.growth.seen_of(a)->cell == cell);
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 1500.0f).at(cell) == 1500.0f);
        GIANT_CHECK(f.growth.seen_more(f.state.scene, nullptr, 1024.0f, 65536.0f).empty());
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).size() == 1);
        GIANT_CHECK(f.run("delete_entities", {{"ids", {a}}}).ok); // (as streamed out)
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).at(cell) == 2048.0f);
        GIANT_CHECK(f.run("undo").ok);
        GIANT_CHECK(f.run("set_entity", {{"id", a}, {"name", "unknown"}}).ok); // cannot be told now: as it was
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).at(cell) == 2048.0f);
        // Back to its own size over a time: let go of by the step that brings it there.
        GIANT_CHECK(f.growth.grow(f.state.scene, a, 1.0f, 0.05).empty() && f.growth.find(a) != nullptr);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok && f.growth.find(a) == nullptr);
        // (To the size it has, over a time: nothing to do.)
        GIANT_CHECK(f.growth.grow(f.state.scene, a, 1.0f, 30.0).empty() && f.growth.find(a) == nullptr);
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).empty());
        // As a save had one whose cell is not in: seen from afar at once.
        GrowthState::Growth big;
        big.size = big.from = big.to = 40.0f;
        const GrowthState::Seen kept{{90, -3}, 7168.0f};
        GIANT_CHECK(f.growth.restore(f.state.scene, f.physics.runs(), 777777, big, &kept));
        GIANT_CHECK(f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).at({90, -3}) == 7168.0f);
        GIANT_CHECK(f.growth.reset(777777) && f.growth.seen_more(f.state.scene, by_height, 1024.0f, 65536.0f).empty());
        GIANT_CHECK(f.growth.grow(f.state.scene, a, 3.0f, 0.0).empty());
    }
    // Full.
    for (usize i = f.growth.growing().size(); i < GrowthState::k_max_growing; ++i) {
        const world::EntityId id = f.person(static_cast<double>(i) * 2.0, 10.0);
        GIANT_CHECK(f.growth.grow(f.state.scene, id, 2.0f, 5.0).empty());
    }
    const world::EntityId over = f.person(0.0, 20.0);
    GIANT_CHECK(!f.run("grow", {{"id", over}, {"size", 2.0}}).ok);
    GIANT_CHECK(f.run("grow", {{"id", a}, {"size", 2.0}}).ok); // one of them already: sent on
}

GIANT_TEST("growth: one growing is moved in place at its size (no cell built again), and back when let go") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    const std::unique_ptr<render::Renderer> renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    Fixture f;
    const world::EntityId a = f.person(2.0, 2.0);
    const world::EntityId b = f.person(5.0, 2.0); // in the same cell
    const auto draw = [&] {
        f.growth.place(f.state.scene, {}, nullptr);
        const std::vector<world::EntityId> moved = f.growth.take_moved();
        scene_frame(f.state.scene, *renderer, meshes, frame, nullptr, nullptr, nullptr, nullptr, {}, nullptr, nullptr, {}, nullptr,
                    nullptr, moved, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &f.growth.poses(), &f.growth.changing());
        frame.take_for_animation();
        (void)frame.take_for_followers();
    };
    const auto instance = [&](world::EntityId id) -> const render::Instance& {
        const SceneFrame::Cell& cell = frame.grid.at(frame.where.at(id));
        const auto slot = std::lower_bound(cell.slots.begin(), cell.slots.end(), id,
                                           [](const SceneFrame::Slot& s, world::EntityId v) { return s.id < v; });
        return frame.instances[cell.first + slot->first];
    };
    // (A cell moved in place keeps the version it had before; one built again has none.)
    const auto in_place = [&] {
        const SceneFrame::Cell& cell = frame.grid.at(frame.where.at(a));
        return cell.prev_version != 0 && cell.changed_count == 1;
    };
    draw();
    GIANT_CHECK(frame.cells_rebuilt >= 1 && instance(a).scale.y == 1.8f && !instance(a).moves && !in_place());
    const usize materials = frame.materials.size();
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("grow", {{"id", a}, {"size", 100.0}, {"seconds", 1.99}}).ok);
    float last = 1.8f;
    for (int i = 0; i < 8; ++i) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.25}}).ok);
        draw();
        // In place: no cell built again, no material made, the one beside it as it was.
        GIANT_CHECK(in_place() && frame.materials.size() == materials);
        // (Out of the still world only while its size changes: standing at its size it is of it again.)
        GIANT_CHECK(instance(a).scale.y > last && instance(a).moves == (i < 7) && instance(b).scale.y == 1.8f && !instance(b).moves);
        last = instance(a).scale.y;
    }
    GIANT_CHECK(near(instance(a).scale.y, 180.0) && near(instance(a).scale.x, 50.0) &&
                instance(a).position == f.state.scene.find(a)->transform.position);
    // Standing at its size: of the still world again, and nothing more to move.
    const u64 version = frame.grid.at(frame.where.at(a)).version;
    draw();
    GIANT_CHECK(frame.grid.at(frame.where.at(a)).version == version && !instance(a).moves);
    // A spurt stopped part way: of the still world from then on; one made a mirror meanwhile is drawn as the scene has it.
    GIANT_CHECK(f.run("grow", {{"id", b}, {"size", 4.0}, {"seconds", 10.0}}).ok && f.run("step_physics", {{"seconds", 1.0}}).ok);
    draw();
    GIANT_CHECK(instance(b).moves && f.growth.changing().contains(b) && instance(b).scale.y > 1.8f);
    GIANT_CHECK(f.run("stop_growth", {{"id", b}}).ok);
    draw();
    GIANT_CHECK(!instance(b).moves && f.growth.changing().empty() && instance(b).scale.y > 1.8f);
    GIANT_CHECK(f.run("grow", {{"id", b}, {"size", 8.0}, {"seconds", 10.0}}).ok && f.run("step_physics", {{"seconds", 1.0}}).ok);
    draw();
    GIANT_CHECK(instance(b).moves);
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"mirror", {{"on", true}}}}).ok);
    draw();
    GIANT_CHECK(!f.growth.poses().contains(b) && f.growth.changing().empty() && instance(b).scale.y == 1.8f);
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"mirror", {{"on", false}}}}).ok && f.run("stop_growth", {{"id", b}, {"reset", true}}).ok);
    draw();
    draw(); // (nothing more to move)
    GIANT_CHECK(frame.cells_rebuilt == 0 && near(instance(a).scale.y, 180.0));
    // Let go: its own size again, in place, and of the still world once more.
    GIANT_CHECK(f.run("stop_growth", {{"id", a}, {"reset", true}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    draw();
    GIANT_CHECK(in_place() && instance(a).scale.y == 1.8f && !instance(a).moves);
}

GIANT_TEST("growth pulses: one pulse's shape: a quick wash, a band climbing her, a swell that settles, all gone at its end") {
    const GrowthPulses::Now start = GrowthPulses::shape(0.0, 3.0);
    GIANT_CHECK(start.pulses == 1 && start.glow == 0.0f && start.swell == 0.0f && start.band_at == 0.0f);
    const GrowthPulses::Now high = GrowthPulses::shape(0.2, 3.0);
    GIANT_CHECK(high.glow == 1.0f && high.light == high.glow && high.swell > 0.5f && high.band > 0.9f && near(high.band_at, 0.2 / 0.9));
    const GrowthPulses::Now later = GrowthPulses::shape(1.5, 3.0);
    GIANT_CHECK(later.glow < 0.3f && later.glow > 0.0f && later.core > later.glow && later.band == 0.0f && later.swell < 0.1f);
    const GrowthPulses::Now ended = GrowthPulses::shape(3.0, 3.0);
    GIANT_CHECK(ended.pulses == 0 && ended.glow == 0.0f && ended.core == 0.0f);
    GIANT_CHECK(GrowthPulses::shape(2.95, 3.0).glow < 0.02f); // (faded to nothing at its end)
    // A longer pulse is the same shape stretched.
    GIANT_CHECK(near(GrowthPulses::shape(0.4, 6.0).glow, high.glow) && near(GrowthPulses::shape(3.0, 6.0).core, later.core));
    GIANT_CHECK(GrowthPulses::shape(std::numeric_limits<double>::quiet_NaN(), 3.0).pulses == 0 && GrowthPulses::shape(1.0, 0.0).pulses == 0);
    // Breasts most, then thighs, the rest less; nothing without a swell.
    std::vector<std::pair<std::string_view, float>> factors;
    GrowthPulses::swell_factors(0.2f, factors);
    const auto factor = [&](std::string_view name) {
        for (const auto& [n, f] : factors) {
            if (n == name) return f;
        }
        return 1.0f;
    };
    GIANT_CHECK(near(factor("CC_Base_L_Breast"), 1.2) && near(factor("CC_Base_R_ThighTwist01"), 1.09) && factor("CC_Base_Head") == 1.0f);
    GrowthPulses::swell_factors(0.0f, factors);
    GIANT_CHECK(factors.empty());
}

GIANT_TEST("growth pulses: each surges her a step bigger, they stack, beat, and end; voices at random, never twice running") {
    Fixture f;
    const world::EntityId a = f.person(0.0, 0.0);
    GIANT_CHECK(!f.run("growth_pulse", {{"id", a}}).ok); // not simulating
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(!f.run("growth_pulse", {{"id", 999999}}).ok);
    auto r = f.run("growth_pulse", {{"id", a}});
    GIANT_CHECK(r.ok && near(r.value["to"].get<float>(), 1.12) && r.value["pulses"] == 1 && r.value["growing"].get<bool>());
    // A press while it surges goes on from where it is heading.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    r = f.run("growth_pulse", {{"id", a}});
    GIANT_CHECK(r.ok && near(r.value["to"].get<float>(), 1.12 * 1.12) && r.value["pulses"] == 2);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0}}).ok);
    GIANT_CHECK(near(f.growth.size(a), 1.12 * 1.12, 1e-3));
    r = f.run("get_growth_pulses");
    GIANT_CHECK(r.ok && r.value["count"] == 2 && r.value["pulsing"].size() == 1 && r.value["pulsing"][0]["pulses"] == 2);
    GIANT_CHECK(r.value["pulsing"][0]["glow"].get<float>() > 0.0f && r.value["pulsing"][0]["glow"].get<float>() <= GrowthPulses::k_most_glow);
    // Two starts, then sparkles, each as strong as its glow then.
    std::vector<GrowthPulses::Beat> beats;
    f.pulses.take(beats);
    GIANT_CHECK(beats.size() > 4 && beats[0].kind == GrowthPulses::BeatKind::start && beats[1].kind == GrowthPulses::BeatKind::start);
    GIANT_CHECK(std::all_of(beats.begin() + 2, beats.end(), [](const GrowthPulses::Beat& b) {
        return b.kind == GrowthPulses::BeatKind::sparkle && b.share > 0.0f && b.share <= 1.0f;
    }));
    f.pulses.take(beats);
    GIANT_CHECK(beats.empty()); // (taken once)
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2.5}}).ok);
    GIANT_CHECK(f.pulses.pulsing().empty() && f.run("get_growth_pulses").value["pulsing"].empty());
    GIANT_CHECK(near(f.growth.size(a), 1.12 * 1.12, 1e-3)); // (she keeps her size)

    // At most k_most_pulses on her at once.
    for (usize i = 0; i < GrowthPulses::k_most_pulses + 3; ++i) GIANT_CHECK(f.run("growth_pulse", {{"id", a}}).ok);
    GIANT_CHECK(f.pulses.pulsing().at(a).pulses == GrowthPulses::k_most_pulses);
    GIANT_CHECK(f.pulses.pulsing().at(a).swell <= GrowthPulses::k_most_swell);

    // How they look: set and kept in range.
    r = f.run("set_growth_pulse", {{"by", 1.5}, {"glow", 7}, {"color", {0.2, 0.9, 0.1}}, {"voices", {"a", "b", "c"}}});
    GIANT_CHECK(r.ok && r.value["by"] == 1.5f && r.value["glow"] == 7.0f && r.value["voices"].size() == 3);
    GIANT_CHECK(!f.run("set_growth_pulse", {{"by", 9}}).ok);
    GIANT_CHECK(f.pulses.look().color.y == 0.9f);
    // Her voice: one at random each pulse, never the same twice running, every one in time.
    f.pulses.take(beats);
    std::vector<i32> picked;
    for (int i = 0; i < 40; ++i) {
        GIANT_CHECK(f.run("growth_pulse", {{"id", a}}).ok);
        f.pulses.take(beats);
        for (const GrowthPulses::Beat& b : beats) {
            if (b.kind == GrowthPulses::BeatKind::start) picked.push_back(b.voice);
        }
        GIANT_CHECK(f.run("stop_growth", {{"id", a}, {"reset", true}}).ok); // (she stays in range)
    }
    GIANT_CHECK(picked.size() == 40);
    bool twice = false;
    for (usize i = 1; i < picked.size(); ++i) twice = twice || picked[i] == picked[i - 1];
    GIANT_CHECK(!twice && std::all_of(picked.begin(), picked.end(), [](i32 v) { return v >= 0 && v < 3; }));
    for (i32 v = 0; v < 3; ++v) GIANT_CHECK(std::find(picked.begin(), picked.end(), v) != picked.end());
    // Stopping the simulation ends them.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.pulses.update(f.state.scene, false, f.physics.runs(), 0.016);
    GIANT_CHECK(f.pulses.pulsing().empty());
}

GIANT_TEST("growth pulses: the glow goes to her slot only, with her feet and height, and a light at her middle") {
    Fixture f;
    const world::EntityId a = f.person(10.0, 0.0);
    const world::EntityId b = f.person(20.0, 0.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    std::vector<render::SkinGlow> glows;
    std::vector<render::LocalLight> lights;
    const std::vector<world::EntityId> slots = {b, a, 999};
    editor::pulse_glows(f.state, slots, glows, lights);
    GIANT_CHECK(glows.size() == 3 && glows[0].strength == 0.0f && glows[1].strength == 0.0f && lights.empty());
    GIANT_CHECK(f.run("growth_pulse", {{"id", a}}).ok);
    GIANT_CHECK(f.pulses.glowing().contains(a) && !f.pulses.glowing().contains(b));
    const std::vector<world::EntityId> redraw = f.pulses.take_redraw();
    GIANT_CHECK(redraw == std::vector<world::EntityId>{a} && f.pulses.take_redraw().empty()); // (once: it can glow from now)
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.2}}).ok);
    f.growth.place(f.state.scene, {}, nullptr);
    editor::pulse_glows(f.state, slots, glows, lights);
    GIANT_CHECK(glows[0].strength == 0.0f && glows[2].strength == 0.0f && glows[1].strength == f.pulses.look().glow);
    const render::SkinGlow& g = glows[1];
    GIANT_CHECK(g.rim > 0.0f && g.band > 0.0f && g.band_at > 0.0f && g.band_at < 1.0f && g.feet.x == 10.0);
    // Her height as drawn: the person's 1.8 m scale, times her size now.
    GIANT_CHECK(near(g.height, 1.7 * 1.8 * f.growth.size(a), 1e-3) && g.core_at.y > g.feet.y && g.core_at.y < g.feet.y + g.height);
    GIANT_CHECK(lights.size() == 1 && lights[0].intensity > 0.0f && lights[0].range <= 300.0f && lights[0].position.x == 10.0);
    // A new run: none can glow, and each that could is drawn again.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("simulate", {{"on", true}}).ok);
    f.pulses.update(f.state.scene, true, f.physics.runs(), 0.016);
    GIANT_CHECK(f.pulses.glowing().empty() && f.pulses.take_redraw() == std::vector<world::EntityId>{a});
    std::vector<GrowthPulses::Beat> beats;
    f.pulses.take(beats);
    GIANT_CHECK(beats.empty()); // (what the last run's pulse set off is not heard in this one)
}
