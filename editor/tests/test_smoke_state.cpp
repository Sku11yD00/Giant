// Smoke and dust that fill rooms, made by blasts and collapses by themselves, and drawn.
#include "../src/break_effects.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/explosives.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/smoke_state.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    EffectsState effects;
    BreakEffects breaking;
    Explosives explosives;
    SmokeState smoke;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.effects = &effects;
        state.break_effects = &breaking;
        state.explosives = &explosives;
        state.smoke = &smoke;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        state.camera.position = {0.0, 1.5, 12.0};
        (void)ok("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}});
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    Json ok(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = run(name, args);
        if (!r.ok) std::printf("  %s: %s\n", name, r.error.c_str());
        GIANT_CHECK(r.ok);
        return r.ok ? r.value : Json::object();
    }
    // A closed brick room, 6 x 3 x 6 m inside, of panels 1.5 m wide.
    world::EntityId room() {
        world::Kit k;
        k.name = "room";
        k.breakable = true;
        const auto put = [&k](const DVec3& p, const Vec3& s) {
            world::KitPiece piece;
            piece.shape = world::Shape::cube;
            piece.transform.position = p;
            piece.transform.scale = s;
            piece.material.surface = world::Surface::brick;
            k.pieces.push_back(piece);
        };
        for (int i = 0; i < 4; ++i) {
            const double at = -2.25 + 1.5 * i;
            for (const double side : {-3.15, 3.15}) {
                put({at, 1.5, side}, {1.5f, 3.0f, 0.3f});
                put({side, 1.5, at}, {0.3f, 3.0f, 1.5f});
            }
        }
        put({0.0, 3.15, 0.0}, {6.6f, 0.3f, 6.6f});
        state.scene.kits.push_back(k);
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "room";
        return state.scene.add(e);
    }
    void frames(int n, Vec3 wind = {}, double dt = 1.0 / 60.0) {
        for (int i = 0; i < n; ++i) {
            physics.update(state.scene, state.scene.take_changes(), dt);
            explosives.update(state, dt);
            effects.follow(state.scene, state.scene.untaken_changes());
            effects.update(state.scene, state.camera.position, dt, [](double, double) { return std::optional<double>(0.0); });
            smoke.update(state, dt, wind);
            breaking.update(state, dt);
            (void)effects.take();
        }
    }
};

} // namespace

GIANT_TEST("smoke: fills the room it is put in and is drawn; a blast opens the wall and it pours out; stopping clears it") {
    Fixture f;
    (void)f.room();
    GIANT_CHECK(!f.run("add_smoke", {{"position", {0, 1, 0}}}).ok); // (not simulating)
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    (void)f.ok("add_smoke", {{"position", {0, 1, 0}}, {"volume", 90}});
    u32 most = 0;
    for (int i = 0; i < 180; ++i) {
        f.frames(1);
        most = std::max(most, f.smoke.drawn());
        GIANT_CHECK(f.effects.stats().smoke <= f.effects.smoke_births_per_frame && f.effects.stats().smoke_cut == 0);
    }
    GIANT_CHECK(most > 0);
    const auto density = [&f](double x, double y, double z) { return f.ok("get_smoke", {{"from", {x, y, z}}})["density"].get<float>(); };
    std::printf("  in: %.2f, outside the wall: %.2f; %u puffs a frame\n", static_cast<double>(density(2.5, 2.5, 2.5)), static_cast<double>(density(4.5, 1.5, 0)), most);
    GIANT_CHECK(density(2.5, 2.5, 2.5) > 0.4f && density(4.5, 1.5, 0) == 0.0f && density(0, 5, 0) == 0.0f);
    GIANT_CHECK(f.ok("get_smoke", {{"from", {-2.5, 1.5, 0}}, {"to", {2.5, 1.5, 0}}})["between"].get<float>() > 2.0f);
    GIANT_CHECK(!f.run("get_smoke", {{"to", {0, 0, 0}}}).ok);
    // A kilogram against the wall from outside.
    GIANT_CHECK(f.ok("explode", {{"position", {3.6, 1.2, 0.75}}, {"kilograms", 1.0}})["loosened"].get<int>() > 0);
    f.frames(120);
    float out = 0.0f;
    for (const sim::Smoke::Cell& c : f.smoke.smoke().cells()) {
        if (std::fabs(c.at.x) > 3.4 || std::fabs(c.at.z) > 3.4 || c.at.y > 3.4) out += c.density * c.size * c.size * c.size;
    }
    std::printf("  2 s after the blast: %.0f m3 outside of %.0f\n", static_cast<double>(out), f.ok("get_smoke")["amount"].get<double>());
    GIANT_CHECK(out > 10.0f);
    (void)f.ok("simulate", {{"on", false}});
    f.frames(1);
    GIANT_CHECK(f.ok("get_smoke")["cells"] == 0 && f.smoke.drawn() == 0);
}

GIANT_TEST("smoke: what comes down raises dust by itself, brick much and glass none; set_smoke turns it down; bad numbers refused") {
    const auto fall = [](float share, world::Surface surface) {
        Fixture f;
        const world::EntityId id = f.room();
        for (world::KitPiece& p : f.state.scene.find_kit("room")->pieces) p.material.surface = surface;
        (void)id;
        (void)f.ok("set_smoke", {{"share", share}});
        (void)f.ok("simulate", {{"on", true}});
        f.frames(2);
        (void)f.ok("impact", {{"point", {0, 1.5, 0}}, {"radius", 6}, {"impulse", 60000}});
        float most = 0.0f;
        for (int i = 0; i < 120; ++i) {
            f.frames(1);
            most = std::max(most, f.smoke.smoke().stats().amount);
        }
        return most;
    };
    const float brick = fall(1.0f, world::Surface::brick), glass = fall(1.0f, world::Surface::glass), none = fall(0.0f, world::Surface::brick);
    std::printf("  a room blown apart: %.0f m3 of dust in brick, %.1f in glass\n", static_cast<double>(brick), static_cast<double>(glass));
    GIANT_CHECK(brick > 10.0f && glass < 0.2f * brick && none == 0.0f);
    Fixture f;
    (void)f.ok("simulate", {{"on", true}});
    GIANT_CHECK(!f.run("add_smoke", {{"position", {0, 1, 0}}, {"volume", 0}}).ok && !f.run("add_smoke", {{"position", {0, 1, 0}}, {"kind", "fog"}}).ok &&
                !f.run("set_smoke", {{"share", 9}}).ok && !f.run("set_smoke", {{"share", -1}}).ok);
}

GIANT_TEST("smoke: a hundred blasts at once in the open keep to the puffs a frame may give and their time") {
    Fixture f;
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    for (int i = 0; i < 100; ++i) (void)f.ok("explode", {{"position", {-45.0 + 10.0 * (i % 10), 1.0, -60.0 + 10.0 * (i / 10)}}, {"kilograms", 20.0}});
    double worst = 0.0, sum = 0.0;
    for (int i = 0; i < 240; ++i) {
        const auto t = std::chrono::steady_clock::now();
        f.smoke.update(f.state, 1.0 / 60.0, {4.0f, 0.0f, 0.0f});
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        worst = std::max(worst, ms);
        sum += ms;
        GIANT_CHECK(f.smoke.drawn() <= f.effects.smoke_births_per_frame);
        f.effects.update(f.state.scene, f.state.camera.position, 1.0 / 60.0, {});
        (void)f.effects.take();
    }
    std::printf("  %.2f ms a frame, %.2f at worst\n", sum / 240.0, worst);
#ifdef NDEBUG
    GIANT_CHECK(sum / 240.0 < 6.0);
#endif // (a debug build with sanitizers on a shared runner: ten times slower and more, by its mood)
}
