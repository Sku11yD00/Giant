// Giant waves on the sea (world::GiantWave, giant_waves.h): how one comes, breaks and goes, what it carries off, and
// its commands.
#include "../src/editor_commands.h"
#include "../src/giant_waves.h"
#include "../src/mesh_library.h"
#include "../src/ui/water_things.h"

#include "giant/core/jobs.h"
#include "giant/sim/physics.h"
#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

world::Water sea_with(std::vector<world::GiantWave> giants) {
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.waves = 0.0f;
    sea.giants = std::move(giants);
    return sea;
}

world::GiantWave wave() {
    world::GiantWave g;
    g.name = "wave";
    g.yaw = -90.0f; // (runs down +X)
    return g;
}

} // namespace

GIANT_TEST("giant waves: one rises, stands up where it is put, breaks from the middle out and is gone; whole in between") {
    const world::GiantWave g = wave();
    const double takes = world::giant_wave_takes(g);
    GIANT_CHECK(takes > 40.0 && takes < 70.0);
    double highest = 0.0, where = 0.0, steepest = 0.0, before = 0.0, jump = 0.0;
    for (double t = 0.0; t < takes; t += 0.05) {
        const world::GiantWaveNow now = world::giant_wave_now(g, t);
        double top = 0.0, low = 0.0, last = 0.0;
        for (double s = -130.0; s <= 130.0; s += 0.5) {
            const world::GiantHere here = world::giant_wave_at(now, now.x + s, 0.0);
            GIANT_CHECK(std::isfinite(here.height) && std::isfinite(here.slope) && here.broken >= 0.0 && here.broken <= 1.0 && here.flow >= 0.0);
            top = std::max(top, here.height);
            low = std::min(low, here.height);
            jump = std::max(jump, std::fabs(here.height - last));
            steepest = std::max(steepest, -here.slope);
            last = here.height;
        }
        GIANT_CHECK(low > -0.11 * 12.0 && std::fabs(top - before) < 0.35);
        before = top;
        if (top > highest) {
            highest = top;
            where = now.x;
        }
        // Its ends stand no higher than its middle, and break later.
        const world::GiantHere middle = world::giant_wave_at(now, now.x, 0.0), end = world::giant_wave_at(now, now.x, 105.0);
        GIANT_CHECK(end.broken <= middle.broken + 1e-9);
    }
    std::printf("    %.1f m at its highest, %.0f m from its place; its front at most %.1f in 1, %.2f m between places half a metre apart; it takes %.0f s\n", highest, where, steepest, jump, takes);
    GIANT_CHECK(highest > 11.0 && highest <= 12.0 && std::fabs(where) < 90.0 && steepest > 2.0 && jump < 5.0);
    GIANT_CHECK(before < 0.2);
    // None before the next.
    world::GiantWave rare = g;
    rare.every = 300.0f;
    GIANT_CHECK(world::giant_wave_now(rare, takes + 1.0).height == 0.0f && world::giant_wave_now(rare, 310.0).height == 12.0f && world::giant_wave_now(rare, -299.0).height == 12.0f);
    // Sent for in the middle of the clock: it starts from nothing.
    rare.start = 137.5;
    GIANT_CHECK(world::giant_wave_now(rare, 137.0).height == 0.0f && world::giant_wave_now(rare, 137.6).progress < -0.99f && world::giant_wave_now(rare, 437.6).progress < -0.99f);
    rare.visible = false;
    GIANT_CHECK(world::giant_wave_now(rare, 10.0).height == 0.0f);
}

GIANT_TEST("giant waves: the height at a place is the shader's own corner's that comes to lie there") {
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> any(0.0, 1.0);
    double worst = 0.0;
    for (int i = 0; i < 4000; ++i) {
        world::GiantWave g = wave();
        g.height = static_cast<float>(1.0 + 59.0 * any(rng));
        g.length = any(rng) < 0.5 ? 0.0f : static_cast<float>(2000.0 * any(rng));
        g.run = static_cast<float>(50.0 + 2000.0 * any(rng));
        const world::GiantWaveNow n = world::giant_wave_now(g, any(rng) * world::giant_wave_takes(g));
        // (water.slang's giant_at anywhere along the crest, a corner `from` ahead of it.)
        const auto ease = [](double a, double b, double v) { const double t = std::clamp((v - a) / (b - a), 0.0, 1.0); return t * t * (3.0 - 2.0 * t); };
        const double u = any(rng) * 1.9 - 0.95, across = u * static_cast<double>(n.half_width), side = (1.0 - u * u) * (1.0 - u * u);
        const double p = static_cast<double>(n.progress) - 0.25 * u * u - 0.03 * std::sin(9.0 * u) - 0.015 * std::sin(23.0 * u), falls = static_cast<double>(n.falls), front = 0.1 * static_cast<double>(n.length), back = 2.0 * front;
        const double tall = static_cast<double>(n.height) * side * ease(-1.0, -0.2, p) * (1.0 - 0.55 * ease(falls, falls + 0.3, p)) * (1.0 - ease(0.55, 1.0, static_cast<double>(n.progress)));
        const double from = (any(rng) * 2.0 - 1.0) * 3.0 * front, q = from / (from > 0.0 ? front : back), bell = std::exp(-q * q), drawn = (from - 2.6 * front) / (1.2 * front);
        const double on = 0.93 * ease(-0.6, 0.0, p) * 1.166 * front * side * bell, high = tall * (bell - 0.1 * std::exp(-drawn * drawn));
        worst = std::max(worst, std::fabs(world::giant_wave_at(n, n.x + from + on, n.z + across).height - high) / static_cast<double>(n.height));
    }
    std::printf("    at most %.6f of its height off\n", worst);
    GIANT_CHECK(worst < 1e-3);
    // Bad numbers: none.
    for (int i = 0; i < 8; ++i) {
        world::GiantWave g = wave();
        if (i == 7) g.start = std::numeric_limits<double>::quiet_NaN();
        float unused = 0.0f;
        const float bad = i % 2 == 0 ? std::numeric_limits<float>::quiet_NaN() : -1.0e9f;
        (i == 0 ? g.height : i == 1 ? g.length : i == 2 ? g.width : i == 3 ? g.run : i == 4 ? g.every : i == 5 ? g.yaw : i == 6 ? g.height : unused) = bad;
        GIANT_CHECK(world::check_giant_wave(g).has_value() && world::giant_wave_now(g, 3.0).height == 0.0f && world::giant_wave_takes(g) == 0.0);
        GIANT_CHECK(world::check_water(sea_with({g})).has_value());
    }
    GIANT_CHECK(world::giant_wave_now(wave(), std::numeric_limits<double>::quiet_NaN()).height == 0.0f);
    GIANT_CHECK(world::check_water(sea_with({wave(), wave()})).has_value() && !world::check_water(sea_with({wave()})).has_value());
}

GIANT_TEST("giant waves: a raft rides one, and what lay asleep on the beach is carried off") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    const auto box = [](const DVec3& at, const Vec3& half, float mass) {
        sim::BodyDesc d;
        d.position = at;
        d.motion = mass > 0.0f ? sim::Motion::dynamic : sim::Motion::fixed;
        d.mass = mass;
        d.parts.push_back({sim::BoxShape{half}});
        return d;
    };
    physics.add(box({-300.0, -20.5, 0.0}, {400.0f, 0.5f, 200.0f}, 0.0f));
    physics.add(box({300.0, 0.0, 0.0}, {250.0f, 0.5f, 200.0f}, 0.0f)); // (land from x = 50, its top half a metre over the sea)
    world::GiantWave g = wave();
    g.height = 8.0f;
    const std::vector<world::Water> water{sea_with({g})};
    physics.set_water(water);
    const sim::BodyId raft = physics.add(box({-60.0, 0.0, 0.0}, {2.0f, 0.3f, 2.0f}, 4000.0f));
    const sim::BodyId sunk = physics.add(box({-30.0, -19.6, 20.0}, {0.3f, 0.3f, 0.3f}, 900.0f)); // (far under it: let lie)
    const sim::BodyId crate = physics.add(box({70.0, 0.81, 5.0}, {0.3f, 0.3f, 0.3f}, 90.0f));
    double seconds = 0.0, rode = 0.0;
    bool slept = false;
    const auto go = [&](double until) {
        for (; seconds < until; seconds += 1.0 / 60.0) {
            physics.set_swell({}, seconds + 1.0 / 60.0);
            physics.step(1.0 / 60.0);
            rode = std::max(rode, physics.state(raft)->position.y);
            slept = slept || !physics.state(crate)->active;
        }
    };
    go(5.0);
    GIANT_CHECK(slept && std::fabs(physics.state(crate)->position.x - 70.0) < 0.01);
    GIANT_CHECK(!physics.state(sunk)->active);
    go(world::giant_wave_takes(g));
    const auto end = physics.state(crate)->position;
    std::printf("    the raft rode up to %.1f m; the crate went from 70 to %.0f m\n", rode, end.x);
    GIANT_CHECK(std::fabs(physics.state(sunk)->position.x + 30.0) < 1.0);
    GIANT_CHECK(rode > 4.0 && rode < 14.0 && end.x > 90.0 && std::isfinite(end.y));
}

GIANT_TEST("giant waves: placed, changed, taken away, undone, saved; as a thing of the editor") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    register_terrain_commands(commands, state);
    register_water_commands(commands, state);
    register_placed_commands(commands, state);
    add_water_things(state);
    const auto run = [&](const char* name, Json args) { return commands.execute(name, args, ai::ExecuteOptions{}); };
    const PlacedKind& kind = *state.placed.find("giant_wave");
    GIANT_CHECK(!run("place_giant_wave", {{"position", {0.0, 0.0, 0.0}}}).ok && !kind.refuses().empty() && kind.count() == 0);
    GIANT_CHECK(run("create_water", {{"name", "sea"}, {"kind", "sea"}, {"level", 0.0}}).ok && kind.refuses().empty());
    GIANT_CHECK(run("place_giant_wave", {{"position", {5.0, 0.0, 6.0}}, {"yaw", 45.0}, {"height", 20.0}}).ok);
    GIANT_CHECK(kind.count() == 1 && kind.row(0).name == "giant wave" && kind.fields(0)["height"] == 20.0);
    for (const auto& ready : kind.ready) {
        Json args = ready.fresh(DVec3{10.0, 0.0, 10.0});
        GIANT_CHECK(run("place_giant_wave", args).ok);
    }
    GIANT_CHECK(kind.count() == 3 && kind.row(2).name == "giant wave 3");
    // Its settings are the command's own: put back as they read, nothing changes.
    const world::GiantWave was = state.scene.water[0].giants[0];
    Json same = kind.fields(0);
    same["name"] = "giant wave";
    GIANT_CHECK(run("set_giant_wave", same).ok && state.scene.water[0].giants[0] == was);
    // Shown again, one sets out then, and undone it goes by the clock it had.
    state.water_seconds = 1030.0;
    GIANT_CHECK(run("set_giant_wave", {{"name", "giant wave"}, {"visible", false}}).ok && run("set_giant_wave", {{"name", "giant wave"}, {"visible", true}}).ok);
    GIANT_CHECK(world::giant_wave_now(state.scene.water[0].giants[0], 1030.5).progress < -0.9f && world::giant_wave_now(state.scene.water[0].giants[0], 1029.9).progress == 0.0f);
    GIANT_CHECK(run("undo", Json::object()).ok && run("undo", Json::object()).ok && state.scene.water[0].giants[0] == was);
    GIANT_CHECK(run("set_giant_wave", {{"name", "giant wave"}, {"new_name", "big one"}, {"visible", false}}).ok && state.scene.water[0].giants[0].name == "big one");
    GIANT_CHECK(!run("set_giant_wave", {{"name", "big one"}, {"new_name", "giant wave 3"}}).ok && !run("set_giant_wave", {{"name", "none"}, {"height", 3.0}}).ok);
    GIANT_CHECK(!run("set_giant_wave", {{"name", "big one"}, {"height", 90.0}}).ok);
    GIANT_CHECK(run("place_giant_wave", {{"position", {0.0, 0.0, 0.0}}}).ok && !kind.refuses().empty() && !run("place_giant_wave", {{"position", {0.0, 0.0, 0.0}}}).ok);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(state.scene), loaded).has_value() && loaded.water == state.scene.water && loaded.water[0].giants.size() == 4);
    GIANT_CHECK(run("remove_giant_wave", {{"name", "big one"}}).ok && kind.count() == 3 && !run("remove_giant_wave", {{"name", "big one"}}).ok);
    GIANT_CHECK(run("undo", Json::object()).ok && kind.count() == 4 && run("redo", Json::object()).ok && kind.count() == 3);
}

GIANT_TEST("giant waves: heard coming, loudest as it breaks by you, not once it is gone") {
    const std::vector<world::Water> water{sea_with({wave()})};
    GiantWaves waves;
    const DVec3 ear{120.0, 3.0, 40.0};
    const auto heard = [&](double seconds) {
        waves.update(water, seconds, 0.0, ear);
        const GiantWaves::Roar roar = waves.roar(ear);
        const DVec3 off = roar.at - ear;
        return roar.loud > 0.0f ? static_cast<double>(roar.loud) / std::max(std::sqrt(dot(off, off)), 2.0) : 0.0;
    };
    const double takes = world::giant_wave_takes(wave());
    const double far = heard(0.3 * takes), by = heard(0.65 * takes);
    std::printf("    %.3f as it rises, %.3f as it goes by\n", far, by);
    GIANT_CHECK(far > 0.0 && far < 0.1 && by > 0.6 && heard(takes + 1.0) == 0.0);
    waves.update(water, 0.65 * takes, 0.0, {1.0e300, std::numeric_limits<double>::quiet_NaN(), 0.0});
    GIANT_CHECK(waves.roar({std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}).loud == 0.0f);
}
