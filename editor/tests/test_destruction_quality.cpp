// Destruction levels: how much there is at once, by level and by hand; the same buildings fall at each.
#include "../src/destruction_quality.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {900, 1, 900}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // A tower of `storeys` rooms 4 m square, of panels a metre wide.
    void tower(int storeys) {
        Json pieces = Json::array();
        const auto add = [&pieces](double x, double y, double z, double sx, double sy, double sz) {
            pieces.push_back({{"shape", "cube"}, {"position", {x, y, z}}, {"scale", {sx, sy, sz}}, {"surface", "brick"}});
        };
        for (int s = 0; s < storeys; ++s) {
            const double y = 3.2 * s;
            for (int k = 0; k < 4; ++k) {
                for (const double at : {-2.0, 2.0}) {
                    for (const double h : {0.75, 2.25}) {
                        add(k - 1.5, y + h, at, 1.0, 1.5, 0.2);
                        add(at, y + h, k - 1.5, 0.2, 1.5, 1.0);
                    }
                }
                add(k - 1.5, y + 3.1, 0.0, 1.0, 0.2, 4.2);
            }
        }
        GIANT_CHECK(run("create_kit", {{"name", "tower"}, {"pieces", pieces}, {"breakable", true}, {"replace", true}}).ok);
    }
};

} // namespace

GIANT_TEST("destruction levels: each more than the last, High as built, a number by hand over it, within bounds") {
    const sim::ScenePhysicsSettings built;
    const DestructionQuality none;
    GIANT_CHECK(none.level() == DestructionLevel::high);
    const sim::ScenePhysicsSettings high = none.physics(built);
    GIANT_CHECK(high.max_loose == built.max_loose && high.max_awake == built.max_awake && high.max_flying == built.max_flying &&
                high.max_bends == built.max_bends && high.simulate_radius == built.simulate_radius && high.rubble_rays == built.rubble_rays &&
                high.breaks_per_step == built.breaks_per_step && high.blow_pieces == built.blow_pieces);
    sim::ScenePhysicsSettings last;
    for (usize i = 0; i < k_destruction_levels; ++i) {
        const auto level = static_cast<DestructionLevel>(i);
        GIANT_CHECK(destruction_level_from_string(to_string(level)) == level);
        DestructionQuality q;
        q.chosen = level;
        const sim::ScenePhysicsSettings s = q.physics(built);
        if (i > 0) {
            GIANT_CHECK(s.max_loose > last.max_loose && s.max_awake > last.max_awake && s.max_flying > last.max_flying && s.max_bends > last.max_bends &&
                        s.simulate_radius > last.simulate_radius && s.rubble_rays > last.rubble_rays && s.breaks_per_step > last.breaks_per_step &&
                        s.blow_pieces > last.blow_pieces && q.amounts().effects > destruction_amounts(static_cast<DestructionLevel>(i - 1)).effects);
        }
        GIANT_CHECK(s.stress == built.stress && s.chunks == built.chunks && s.smooth == built.smooth); // (what breaks is not the level's)
        last = s;
    }
    DestructionQuality by_hand;
    by_hand.chosen = DestructionLevel::low;
    by_hand.max_loose = 4000000000u;
    by_hand.simulate_radius = 1.0;
    GIANT_CHECK(by_hand.amounts().max_loose == DestructionQuality::k_most_loose && by_hand.amounts().simulate_radius == DestructionQuality::k_least_radius);
    GIANT_CHECK(by_hand.amounts().max_awake == destruction_amounts(DestructionLevel::low).max_awake);
    GIANT_CHECK(!destruction_level_from_string("auto") && !destruction_level_from_string("High"));
}

GIANT_TEST("destruction levels: the command sets, gives back and refuses; the marks kept go with the level") {
    Fixture f;
    ai::CommandResult r = f.run("set_destruction_quality");
    GIANT_CHECK(r.ok && r.value["level"] == "high" && r.value["auto"] == true && r.value["max_loose"] == 4096);
    const usize marks = f.physics.marks().most();
    r = f.run("set_destruction_quality", {{"level", "ultra"}, {"max_bends", 7}});
    GIANT_CHECK(r.ok && r.value["level"] == "ultra" && r.value["auto"] == false && r.value["max_loose"] == 8192 && r.value["max_bends"] == 7);
    GIANT_CHECK(f.physics.bodies().settings().max_loose == 8192 && f.physics.bodies().settings().max_bends == 7 && f.physics.marks().most() == 2 * marks);
    r = f.run("set_destruction_quality", {{"level", "auto"}, {"max_bends", nullptr}});
    GIANT_CHECK(r.ok && r.value["auto"] == true && r.value["max_bends"] == 512 && f.physics.destruction() == DestructionQuality{});
    DestructionQuality q;
    GIANT_CHECK(destruction_level_for(std::nullopt) == DestructionLevel::high && destruction_level_for(render::GraphicsQuality::ultra) == DestructionLevel::ultra &&
                destruction_level_for(render::GraphicsQuality::medium) == DestructionLevel::medium);
    q.automatic = destruction_level_for(render::GraphicsQuality::low); // (as the graphics level sets it)
    f.physics.set_destruction(q);
    GIANT_CHECK(f.run("set_destruction_quality").value["level"] == "low");
    for (const Json& bad : {Json{{"level", "best"}}, Json{{"max_loose", -1}}, Json{{"max_loose", 1e9}}, Json{{"simulate_radius", 1}}, Json{{"max_awake", 2.5}}}) {
        GIANT_CHECK(!f.run("set_destruction_quality", bad).ok);
    }
    GIANT_CHECK(f.physics.destruction() == q);
}

GIANT_TEST("destruction levels: a row of towers falls the same at each, with no more bodies than it allows; changed as it falls") {
    u32 down[k_destruction_levels] = {};
    for (usize i = 0; i < k_destruction_levels; ++i) {
        Fixture f;
        const char* level = to_string(static_cast<DestructionLevel>(i));
        GIANT_CHECK(f.run("set_destruction_quality", {{"level", level}}).ok);
        const u32 most = f.physics.bodies().settings().max_loose;
        f.tower(6);
        for (int k = 0; k < 10; ++k) GIANT_CHECK(f.run("create_entity", {{"kit", "tower"}, {"position", {14.0 * k, 0.0, 0.0}}}).ok);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (int k = 0; k < 10; ++k) GIANT_CHECK(f.run("impact", {{"point", {14.0 * k, 1.5, 2.5}}, {"radius", 4.5}, {"impulse", 60000}}).ok);
        const u32 standing = f.physics.world().stats().bodies; // (the rest is what came loose, one body a piece or several still joined)
        u32 loose = 0;
        for (int step = 0; step < 24; ++step) {
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
            loose = std::max(loose, f.physics.world().stats().bodies - std::min(standing, f.physics.world().stats().bodies));
        }
        const sim::ScenePhysicsStats s = f.physics.bodies().stats();
        down[i] = s.loose_pieces + s.rubble;
        std::printf("  %s: %u down (%u of them bodies at once at most, %u allowed)\n", level, down[i], loose, most);
        GIANT_CHECK(down[i] > 500 && loose <= most + 1);
        // From the most to the least as it lies there, and a blow after: no more than there were, and it goes on.
        GIANT_CHECK(f.run("set_destruction_quality", {{"level", "low"}, {"max_loose", 100}, {"max_awake", 20}, {"max_bends", 0}}).ok);
        GIANT_CHECK(f.run("impact", {{"point", {0.0, 5.0, 0.0}}, {"radius", 12}, {"impulse", 60000}}).ok);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1}}).ok && f.physics.bodies().stats().rubble > 0);
        // Another tower struck then falls as bodies again: what lies there makes way.
        GIANT_CHECK(f.run("create_entity", {{"kit", "tower"}, {"position", {-30.0, 0.0, 0.0}}}).ok);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 4}}).ok);
        GIANT_CHECK(f.run("impact", {{"point", {-30.0, 1.5, 2.5}}, {"radius", 4.5}, {"impulse", 60000}}).ok);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        GIANT_CHECK(f.physics.world().stats().active > 5 && f.physics.world().stats().bodies <= standing + 102);
    }
    for (const u32 d : down) GIANT_CHECK(d >= down[2] * 9 / 10 && d <= down[2] * 11 / 10);
}
