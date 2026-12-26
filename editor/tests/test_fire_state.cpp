// Fire: takes light by material, spreads, burns a house down, is put out by rain and by hand.
#include "../src/break_effects.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/explosives.h"
#include "../src/fire_state.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/smoke_state.h"
#include "../src/panel_sections.h"
#include "../src/ui/command_section.h"

#include "giant_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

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
    FireState fire;
    EditorState state;
    double worst = 0.0; // ms of the fire's own, the longest frame
    int frame = 0;
    std::vector<std::pair<int, render::ParticleBurst>>* drawn = nullptr; // (every burst by its frame, if asked for)
    float rain = 0.0f;
    Vec3 wind{};
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.effects = &effects;
        state.break_effects = &breaking;
        state.explosives = &explosives;
        state.smoke = &smoke;
        state.fire = &fire;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        state.camera.position = {0.0, 1.5, 14.0};
        (void)ok("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}});
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    Json ok(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = run(name, args);
        if (!r.ok) std::printf("  %s: %s\n", name, r.error.c_str());
        GIANT_CHECK(r.ok);
        return r.ok ? r.value : Json::object();
    }
    // A house of `storeys`, 6 m square: walls of 1.5 m panels 0.1 m thick, a floor of planks over each.
    world::EntityId house(world::Surface surface, int storeys = 2, const DVec3& at = {}) {
        if (state.scene.find_kit("house") == nullptr) {
            world::Kit k;
            k.name = "house";
            k.breakable = true;
            const auto put = [&](const DVec3& p, const Vec3& s) {
                world::KitPiece piece;
                piece.shape = world::Shape::cube;
                piece.transform.position = p;
                piece.transform.scale = s;
                piece.material.surface = surface;
                k.pieces.push_back(piece);
            };
            for (int f = 0; f < storeys; ++f) {
                for (int i = 0; i < 4; ++i) {
                    const double along = -2.25 + 1.5 * i;
                    for (const double side : {-3.05, 3.05}) {
                        put({along, 3.0 * f + 1.45, side}, {1.5f, 2.9f, 0.1f});
                        put({side, 3.0 * f + 1.45, along}, {0.1f, 2.9f, 1.5f});
                    }
                    put({along, 3.0 * f + 2.95, 0.0}, {1.5f, 0.1f, 6.2f});
                }
            }
            state.scene.kits.push_back(k);
        }
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "house";
        e.transform.position = at;
        return state.scene.add(e);
    }
    void frames(int n, double dt = 1.0 / 60.0) {
        for (int i = 0; i < n; ++i) {
            physics.update(state.scene, state.scene.take_changes(), dt);
            explosives.update(state, dt);
            effects.follow(state.scene, state.scene.untaken_changes());
            effects.update(state.scene, state.camera.position, dt, [](double, double) { return std::optional<double>(0.0); });
            const giant::test::Work work;
            fire.update(state, dt, wind, rain);
            worst = std::max(worst, work.ms());
            smoke.update(state, dt, wind);
            breaking.update(state, dt);
            for (const render::ParticleBurst& b : effects.take()) {
                if (drawn != nullptr) drawn->push_back({frame, b});
            }
            ++frame;
        }
    }
    // Its pieces that came at least half a metre down from where they were built.
    usize down(world::EntityId id) {
        const auto it = physics.piece_poses().find(id);
        if (it == physics.piece_poses().end()) return 0;
        const world::Entity& e = *state.scene.find(id);
        const world::Kit& kit = *state.scene.find_kit(e.kit);
        usize n = 0;
        for (const sim::PiecePose& p : it->second) n += p.at.position.y < e.transform.position.y + kit.pieces[p.piece].transform.position.y - 0.5 ? 1u : 0u;
        return n;
    }
};

} // namespace

GIANT_TEST("fire: a wooden house set alight at one wall burns, smokes, glows, blackens and comes down; stopping puts it back") {
    Fixture f;
    const world::EntityId id = f.house(world::Surface::wood);
    GIANT_CHECK(!f.run("ignite", {{"entity", id}, {"piece", 0}}).ok); // (not simulating)
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    GIANT_CHECK(!f.run("ignite", {{"entity", id}}).ok && !f.run("ignite", {{"entity", id}, {"piece", 999}}).ok && !f.run("ignite", {{"position", {80, 1, 0}}}).ok);
    GIANT_CHECK(f.ok("ignite", {{"entity", id}, {"piece", 0}})["lit"] == 1 && !f.run("ignite", {{"entity", id}, {"piece", 0}}).ok);
    u32 flames = 0;
    for (int i = 0; i < 60; ++i) {
        f.frames(1);
        flames += f.effects.stats().smoke;
    }
    GIANT_CHECK(flames > 0 && !f.effects.lights().empty() && f.fire.heard().gain > 0.0f);
    int all = 0, first_down = 0, half_down = 0;
    usize most = 0;
    for (int s = 1; s <= 240 && !(f.fire.burning() == 0 && s > 30); ++s) {
        f.frames(60);
        most = std::max(most, f.fire.burning());
        if (all == 0 && f.fire.spots().size() >= 40) all = s;
        if (first_down == 0 && f.down(id) > 0) first_down = s;
        if (half_down == 0 && f.down(id) >= 20) half_down = s;
        GIANT_CHECK(f.effects.stats().smoke_cut == 0);
        if (s == 40) {
            std::vector<render::Decal> black;
            f.fire.decals(f.state, 0.001f, black);
            GIANT_CHECK(black.size() > 4 && std::any_of(black.begin(), black.end(), [](const render::Decal& d) { return d.emissive.x > 0.1f; }));
            GIANT_CHECK(f.smoke.smoke().stats().amount > 20.0f);
        }
    }
    std::printf("  all warm at %d s, first piece down %d s, half %d s; most alight %zu, burnt %llu, down %zu of 40; %.2f ms at worst\n", all, first_down, half_down,
                most, static_cast<unsigned long long>(f.fire.burnt()), f.down(id), f.worst);
    GIANT_CHECK(all > 0 && first_down >= 15 && half_down > first_down && half_down < 150 && f.down(id) >= 38 && f.fire.burning() == 0);
    // Nothing of it stands: a ray down where its walls and floors were meets it low or not at all.
    for (const double x : {-3.05, -1.5, 0.0, 1.5, 3.05}) {
        const auto hit = f.physics.world().raycast({x, 20.0, 0.0}, {0.0f, -1.0f, 0.0f}, 40.0);
        GIANT_CHECK(hit && hit->point.y < 1.5);
    }
    (void)f.ok("simulate", {{"on", false}});
    f.frames(1);
    GIANT_CHECK(f.fire.spots().empty() && f.down(id) == 0);
}

GIANT_TEST("fire: only what burns takes light; a kit's burns and set_fire's spread turn it down; wet it goes out") {
    Fixture f;
    const world::EntityId id = f.house(world::Surface::brick);
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    GIANT_CHECK(!f.run("ignite", {{"entity", id}, {"piece", 0}}).ok && !f.run("ignite", {{"position", {0, 1, 3}}, {"radius", 5}}).ok);
    (void)f.ok("simulate", {{"on", false}});
    for (world::KitPiece& p : f.state.scene.find_kit("house")->pieces) p.material.surface = world::Surface::wood;
    GIANT_CHECK(f.ok("set_kit_breakable", {{"name", "house"}, {"breakable", true}, {"burns", 0}})["burns"] == 0);
    f.frames(1);
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    GIANT_CHECK(!f.run("ignite", {{"entity", id}, {"piece", 0}}).ok);
    (void)f.ok("simulate", {{"on", false}});
    (void)f.ok("set_kit_breakable", {{"name", "house"}, {"breakable", true}, {"burns", 1}});
    (void)f.ok("set_fire", {{"spread", 0}});
    f.frames(1);
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    (void)f.ok("ignite", {{"entity", id}, {"piece", 0}});
    f.frames(900);
    GIANT_CHECK(f.fire.burning() == 1 && f.fire.spots().size() == 1);
    // Spreading; then put out by hand, and it stays out a while.
    (void)f.ok("set_fire", {{"spread", 3}});
    f.frames(600);
    const usize burning = f.fire.burning();
    GIANT_CHECK(burning > 3);
    GIANT_CHECK(f.ok("extinguish")["out"] == burning && f.fire.burning() == 0);
    f.frames(300);
    GIANT_CHECK(f.fire.burning() == 0 && f.ok("set_fire")["burning"] == 0);
    GIANT_CHECK(!f.run("extinguish", {{"radius", 2}}).ok && !f.run("set_fire", {{"spread", -1}}).ok);
}

GIANT_TEST("fire: it crosses to the house next to it, also once the two are one broken building") {
    for (const bool joined : {false, true}) {
        Fixture f;
        const world::EntityId a = f.house(world::Surface::wood), b = f.house(world::Surface::wood, 2, {6.25, 0.0, 0.0});
        (void)f.ok("simulate", {{"on", true}});
        f.frames(2);
        (void)f.ok("set_fire", {{"spread", 4}});
        if (joined) (void)f.ok("impact", {{"point", {-3.05, 4.5, 2.25}}, {"radius", 0.5}, {"impulse", 4000}});
        f.frames(2);
        GIANT_CHECK((f.ok("get_physics")["joined"].get<int>() == 2) == joined);
        (void)f.ok("ignite", {{"entity", a}, {"piece", 8}}); // (a panel of the wall by the other)
        const auto caught = [&](world::EntityId id) {
            return std::any_of(f.fire.spots().begin(), f.fire.spots().end(), [id](const auto& s) { return s.entity == id && s.lit; });
        };
        GIANT_CHECK(caught(a) && !caught(b));
        for (int s = 0; s < 60 && !caught(b); ++s) f.frames(60);
        GIANT_CHECK(caught(b));
    }
}

GIANT_TEST("fire: a hard rain puts out what the sky is over, not what is under a roof; it goes down the wind; a blast sets it") {
    Fixture f;
    const auto plank = [&f](const DVec3& at) {
        world::Entity e;
        e.shape = world::Shape::cube;
        e.transform.position = at;
        e.transform.scale = {1.0f, 0.3f, 1.0f};
        e.material.surface = world::Surface::wood;
        return f.state.scene.add(e);
    };
    const world::EntityId open = plank({-20.0, 0.2, 0.0}), under = plank({20.0, 0.2, 0.0});
    world::Entity roof;
    roof.shape = world::Shape::cube;
    roof.transform.position = {20.0, 4.0, 0.0};
    roof.transform.scale = {6.0f, 0.2f, 6.0f};
    (void)f.state.scene.add(roof);
    // A row beside another each way of one, 1.2 m apart.
    std::vector<world::EntityId> row;
    for (int i = -5; i <= 5; ++i) row.push_back(plank({1.7 * i, 0.2, -30.0}));
    (void)f.ok("simulate", {{"on", true}});
    f.frames(3);
    (void)f.ok("ignite", {{"entity", open}});
    (void)f.ok("ignite", {{"entity", under}});
    f.rain = 1.0f;
    f.frames(900);
    const auto lit = [&f](world::EntityId id) {
        return std::any_of(f.fire.spots().begin(), f.fire.spots().end(), [id](const FireState::Spot& s) { return s.entity == id && s.lit; });
    };
    GIANT_CHECK(!lit(open) && lit(under));
    (void)f.ok("extinguish");
    f.rain = 0.0f;
    f.wind = {12.0f, 0.0f, 0.0f};
    (void)f.ok("ignite", {{"entity", row[5]}});
    double first = 0.0, last = 0.0;
    for (int s = 0; s < 60; ++s) {
        f.frames(60);
        for (usize i = 0; i < row.size(); ++i) {
            if (!lit(row[i])) continue;
            first = std::min(first, static_cast<double>(i) - 5.0);
            last = std::max(last, static_cast<double>(i) - 5.0);
        }
    }
    std::printf("  in 60 s in 12 m/s: %.0f up the wind, %.0f down\n", -first, last);
    GIANT_CHECK(last >= 2.0 && last > -first);
    (void)f.ok("extinguish");
    (void)f.house(world::Surface::wood, 1, {0.0, 0.0, 40.0});
    f.frames(3);
    (void)f.ok("explode", {{"position", {0, 1, 42}}, {"kilograms", 2}});
    GIANT_CHECK(f.fire.burning() > 0);
}

GIANT_TEST("fire: a piece already fallen burns through and what lies on it drops; burnt out it does not burn again") {
    Fixture f;
    // A brick slab on two wooden props, on the ground: knocked loose first, whole.
    world::Kit k;
    k.name = "props";
    k.breakable = true;
    const auto put = [&k](const DVec3& p, const Vec3& s, world::Surface surface) {
        world::KitPiece piece;
        piece.shape = world::Shape::cube;
        piece.transform.position = p;
        piece.transform.scale = s;
        piece.material.surface = surface;
        k.pieces.push_back(piece);
    };
    put({-1.0, 0.5, 0.0}, {0.6f, 1.0f, 0.6f}, world::Surface::wood);
    put({1.0, 0.5, 0.0}, {0.6f, 1.0f, 0.6f}, world::Surface::wood);
    put({0.0, 1.1, 0.0}, {3.0f, 0.2f, 1.0f}, world::Surface::stone);
    f.state.scene.kits.push_back(k);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "props";
    const world::EntityId id = f.state.scene.add(e);
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    (void)f.ok("ignite", {{"entity", id}, {"piece", 0}});
    (void)f.ok("ignite", {{"entity", id}, {"piece", 1}});
    for (int s = 0; s < 240 && f.fire.burning() > 0; ++s) f.frames(60);
    f.frames(120);
    const auto top = f.physics.world().raycast({0.0, 5.0, 0.0}, {0.0f, -1.0f, 0.0f}, 10.0);
    std::printf("  the slab's top is at %.2f m\n", top ? top->point.y : -1.0);
    GIANT_CHECK(top && top->point.y < 0.7 && f.fire.burnt() == 2);
    GIANT_CHECK(!f.run("ignite", {{"entity", id}, {"piece", 0}}).ok);
}

GIANT_TEST("fire: a kit made smaller while its placements burn; a crate carried off burns where it is; Low burns fewer from the first") {
    Fixture f;
    std::vector<world::EntityId> houses;
    for (int i = 0; i < 6; ++i) houses.push_back(f.house(world::Surface::wood, 1, {8.0 * i, 0.0, 0.0}));
    world::Entity crate;
    crate.shape = world::Shape::cube;
    crate.transform.position = {0.0, 0.3, 30.0};
    crate.transform.scale = {0.4f, 0.4f, 0.4f};
    crate.material.surface = world::Surface::wood;
    crate.body = world::BodyKind::dynamic;
    const world::EntityId box = f.state.scene.add(crate);
    (void)f.ok("simulate", {{"on", true}});
    f.frames(5);
    (void)f.ok("swing", {{"origin", {0, 0.25, 31}}, {"direction", {0, 0, -1}}, {"impulse", 1200}});
    f.frames(240);
    const DVec3 now = f.physics.bodies().poses().at(box).position;
    GIANT_CHECK(std::fabs(now.z - 30.0) > 1.0 || std::fabs(now.x) > 1.0);
    GIANT_CHECK(f.ok("ignite", {{"position", {now.x, now.y, now.z}}})["lit"] == 1);
    for (const world::EntityId id : houses) (void)f.ok("ignite", {{"entity", id}, {"piece", 11}});
    f.frames(600);
    GIANT_CHECK(f.fire.burning() > 6);
    f.state.scene.find_kit("house")->pieces.resize(2);
    f.frames(120);
    for (const FireState::Spot& s : f.fire.spots()) GIANT_CHECK(s.entity == 0 || s.piece == FireState::k_no_piece || s.piece < 2 || !s.lit);
    (void)f.ok("simulate", {{"on", false}});
    Fixture g;
    for (int i = 0; i < 20; ++i) (void)g.house(world::Surface::wood, 2, {8.0 * (i % 5), 0.0, -8.0 * (i / 5)});
    (void)g.ok("set_destruction_quality", {{"level", "low"}});
    (void)g.ok("simulate", {{"on", true}});
    g.frames(3);
    (void)g.ok("ignite", {{"position", {16, 3, -12}}, {"radius", 100}});
    GIANT_CHECK(g.fire.burning() == FireState::k_most_burning / 3 || g.fire.burning() < FireState::k_most_burning / 2);
    const usize lit = g.fire.burning();
    g.frames(120);
    GIANT_CHECK(g.fire.burning() <= lit);
    GIANT_CHECK(!g.run("ignite", {{"position", {16, 3, -12}}, {"radius", 100}}).ok);
}

GIANT_TEST("fire: what waits for room burns in its turn; hidden, deleted and put out by the thousand it neither leaks nor stops taking light") {
    const auto crate = [](Fixture& f, const DVec3& at) {
        world::Entity e;
        e.shape = world::Shape::cube;
        e.transform.position = at;
        e.transform.scale = {0.4f, 0.4f, 0.4f};
        e.material.surface = world::Surface::wood;
        return f.state.scene.add(e);
    };
    const auto lit = [](const Fixture& f) {
        return static_cast<usize>(std::count_if(f.fire.spots().begin(), f.fire.spots().end(), [](const FireState::Spot& s) { return s.lit; }));
    };
    const auto run = [](Fixture& f, int seconds) {
        for (int i = 0; i < 10 * seconds; ++i) f.fire.step(f.state, 0.1);
    };
    {
        // More at once than Low lets burn: the rest wait, and all of them have burnt in the end; the same each time.
        Fixture f;
        for (int i = 0; i < 800; ++i) (void)crate(f, {6.0 * (i % 30) - 90.0, 0.2, 6.0 * (i / 30) - 80.0});
        (void)f.ok("set_destruction_quality", {{"level", "low"}});
        (void)f.ok("simulate", {{"on", true}});
        f.frames(2);
        (void)f.ok("ignite", {{"position", {0, 0, 0}}, {"radius", 200}});
        run(f, 1500);
        std::printf("  %llu of 800 burnt\n", static_cast<unsigned long long>(f.fire.burnt()));
        GIANT_CHECK(f.fire.burnt() == 800 && f.fire.burning() == 0);
    }
    {
        // Hidden and shown, or gone, while it burns.
        Fixture f;
        std::vector<world::EntityId> all;
        for (int i = 0; i < 40; ++i) all.push_back(crate(f, {10.0 * (i % 10), 0.2, -10.0 * (i / 10)}));
        const world::EntityId home = f.house(world::Surface::wood, 1, {60.0, 0.0, 40.0});
        (void)f.ok("simulate", {{"on", true}});
        (void)f.ok("set_fire", {{"spread", 0}});
        f.frames(3);
        for (usize i = 0; i < all.size(); ++i) {
            GIANT_CHECK(f.fire.ignite(f.state, all[i], std::nullopt));
            f.frames(16);
            if (i % 4 == 3) {
                GIANT_CHECK(f.state.scene.remove(all[i]));
                f.frames(16);
                continue;
            }
            f.state.scene.modify(all[i])->visible = false;
            f.frames(16 + static_cast<int>(i % 7));
            GIANT_CHECK(f.fire.burning() == lit(f));
            f.state.scene.modify(all[i])->visible = true;
            (void)f.fire.ignite(f.state, all[i], std::nullopt);
            f.frames(3);
        }
        GIANT_CHECK(f.fire.ignite(f.state, home, 0));
        run(f, 300);
        GIANT_CHECK(f.fire.burning() == 0 && lit(f) == 0);
        GIANT_CHECK(!f.fire.ignite(f.state, home, 0));
        f.state.scene.modify(home)->visible = false;
        run(f, 3);
        f.state.scene.modify(home)->visible = true;
        GIANT_CHECK(!f.fire.ignite(f.state, home, 0) && !f.fire.ignite(f.state, all[0], std::nullopt));
    }
    {
        // Put out by the thousand: another still takes light, and what was charred has as much less to burn.
        Fixture f;
        std::vector<world::EntityId> all;
        for (int i = 0; i < 9000; ++i) all.push_back(crate(f, {3.0 * (i % 100), 0.2, 3.0 * (i / 100)}));
        (void)f.ok("simulate", {{"on", true}});
        (void)f.ok("set_fire", {{"spread", 0}});
        f.frames(2);
        for (usize i = 0; i < all.size();) {
            for (usize n = 0; n < 1000 && i < all.size(); ++n, ++i) (void)f.fire.ignite(f.state, all[i], std::nullopt);
            run(f, 20);
            (void)f.ok("extinguish");
            run(f, 1);
        }
        GIANT_CHECK(f.fire.spots().size() < FireState::k_most_known);
        GIANT_CHECK(f.fire.ignite(f.state, all[8999], std::nullopt) && f.fire.ignite(f.state, all[0], std::nullopt));
        for (const FireState::Spot& s : f.fire.spots()) GIANT_CHECK(s.entity != all[0] || s.fuel < s.whole - 15.0f);
    }
}

GIANT_TEST("fire: a blast in a town of ten thousand brick houses costs its frame next to nothing") {
    Fixture f;
    (void)f.house(world::Surface::brick, 1, {});
    for (int i = 1; i < 10000; ++i) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "house";
        e.transform.position = {20.0 * (i % 100), 0.0, 20.0 * (i / 100)};
        (void)f.state.scene.add(e);
    }
    (void)f.ok("simulate", {{"on", true}});
    double all = 0.0;
    for (int i = 0; i < 100; ++i) {
        const giant::test::Work work;
        GIANT_CHECK(f.fire.heat(f.state, {1000.0, 50.0, 1000.0}, 10.0f, 2.0f) == 0);
        all += work.ms();
    }
    std::printf("  100 blasts: %.2f ms\n", all);
    GIANT_CHECK(giant::test::in_time(all < 30.0));
}

GIANT_TEST("fire: thirty houses alight at once keep to how many may burn, what is drawn and their time") {
    Fixture f;
    for (int i = 0; i < 30; ++i) (void)f.house(world::Surface::wood, 3, {-50.0 + 20.0 * (i % 6), 0.0, -20.0 - 20.0 * (i / 6)});
    (void)f.ok("simulate", {{"on", true}});
    f.frames(5);
    (void)f.ok("ignite", {{"position", {0, 5, -60}}, {"radius", 200}});
    GIANT_CHECK(f.fire.burning() == FireState::k_most_burning);
    f.worst = 0.0;
    f.frames(300);
    std::printf("  %zu burning: the fire's own %.2f ms at worst\n", f.fire.burning(), f.worst);
    GIANT_CHECK(f.fire.burning() <= FireState::k_most_burning && f.effects.stats().smoke_cut == 0 && f.effects.lights().size() <= FireState::k_most_lights && giant::test::in_time(f.worst < 60.0));
}

GIANT_TEST("fire: a wall burns in tongues with dark between them that wander, and a crate alight beside a great fire is never dark") {
    Fixture f;
    const world::EntityId house = f.house(world::Surface::wood, 3);
    for (int i = 0; i < 12; ++i) (void)f.house(world::Surface::wood, 3, {-50.0 + 20.0 * (i % 6), 0.0, -30.0 - 20.0 * (i / 6)});
    world::Entity crate;
    crate.shape = world::Shape::cube;
    crate.transform.position = {9.0, 0.5, 8.0};
    crate.material.surface = world::Surface::wood;
    (void)f.state.scene.add(crate);
    (void)f.ok("simulate", {{"on", true}});
    f.frames(5);
    (void)f.ok("ignite", {{"position", {0, 5, 0}}, {"radius", 100}});
    f.frames(30);
    std::vector<std::pair<int, render::ParticleBurst>> drawn;
    f.drawn = &drawn;
    const int from = f.frame;
    f.frames(180);
    // The crate's flames: how many frames at most without one born.
    int last = from, longest = 0;
    usize on_crate = 0;
    // The front of the house (z = 3.1), 1 m by 1 m, in the first half second and the last.
    std::array<std::array<int, 6 * 9>, 2> wall{};
    for (const auto& [frame, b] : drawn) {
        const DVec3 at = b.position;
        if (std::fabs(at.x - 9.0) < 1.2 && std::fabs(at.z - 8.0) < 1.2) {
            longest = std::max(longest, frame - last);
            last = frame;
            ++on_crate;
        }
        const int half = frame < from + 30 ? 0 : frame >= from + 150 ? 1 : 2;
        if (half < 2 && at.z > 3.0 && at.z < 3.8 && std::fabs(at.x) < 3.0 && at.y > 0.0 && at.y < 9.0) {
            ++wall[static_cast<usize>(half)][static_cast<usize>(at.y) * 6 + static_cast<usize>(at.x + 3.0)];
        }
    }
    int moved = 0;
    for (std::array<int, 54>& w : wall) {
        std::array<int, 54> sorted = w;
        std::sort(sorted.begin(), sorted.end());
        std::printf("  a square metre of wall: %d flames in the darkest quarter's best, %d in the brightest's least\n", sorted[13], sorted[40]);
        GIANT_CHECK(sorted[40] >= 2 && sorted[40] >= 2 * sorted[13]);
    }
    for (usize i = 0; i < 54; ++i) moved += std::abs(wall[0][i] - wall[1][i]) > std::max(wall[0][i], wall[1][i]) / 2 ? 1 : 0;
    std::printf("  crate: %zu flames, %d frames at most without; %d of 54 changed\n", on_crate, longest, moved);
    GIANT_CHECK(on_crate > 20 && longest < 45 && moved > 10);
    GIANT_CHECK(f.fire.burning() > 300 && f.state.scene.find(house) != nullptr);
}

GIANT_TEST("test menu: destruction's five each work on what the view looks at, and say so when there is nothing") {
    Fixture f;
    const world::EntityId id = f.house(world::Surface::wood);
    add_engine_sections(f.commands, f.state);
    const auto press = [&f](std::string_view name) {
        for (const TestAction& a : f.state.tests.actions()) {
            if (a.name == name) return f.run(a.command.c_str(), TestActions::args_for(a, f.state));
        }
        GIANT_CHECK(false);
        return ai::CommandResult::failure("not in the menu");
    };
    GIANT_CHECK(!press("Set it alight").ok && !press("Blast where you look").ok); // (not simulating)
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    f.state.camera.pitch_degrees = f.state.camera.yaw_degrees = 0.0f;
    f.state.camera.position = {0.75, 1.5, 14.0}; // (11 m before the front wall, looking at it)
    GIANT_CHECK(press("Swing a hammer").value["hit"] == false);
    const ai::CommandResult alight = press("Set it alight");
    GIANT_CHECK(alight.ok && alight.value["lit"] > 0 && f.fire.burning() > 0);
    (void)f.ok("extinguish");
    f.state.camera.position.z = 6.0;
    const ai::CommandResult blow = press("Swing a hammer");
    GIANT_CHECK(blow.ok && blow.value["hit"] == true && blow.value["entity"] == id);
    const ai::CommandResult charge = press("Plant a charge");
    GIANT_CHECK(charge.ok && charge.value["on"] == id);
    f.frames(30);
    GIANT_CHECK(f.explosives.charges().size() == 1 && f.explosives.blasts() == 0); // it waits
    GIANT_CHECK(press("Set off every charge").value["count"] == 1);
    f.frames(5);
    GIANT_CHECK(f.explosives.charges().empty() && f.explosives.blasts() == 1);
    f.state.camera.position = {-14.0, 1.5, 0.75};
    f.state.camera.yaw_degrees = -90.0f; // (its left wall)
    GIANT_CHECK(press("Blast where you look").ok);
    f.frames(60); // (what it broke falls)
    GIANT_CHECK(f.explosives.charges().empty() && f.explosives.blasts() == 2 && f.down(id) > 0);
    f.state.camera.pitch_degrees = 89.0f; // the sky
    GIANT_CHECK(!press("Blast where you look").ok && !press("Plant a charge").ok && !press("Set it alight").ok);
    GIANT_CHECK(!f.run("ignite", {{"reach", 5}, {"position", {0, 1, 3}}}).ok && !f.run("ignite").ok);
}
