// Followers: entities that follow the player or another entity at whatever
// size they are: sent again as their leader moves, standing off by their
// size, running when far, turning to face their leader, within a budget.
#include "../src/editor_commands.h"
#include "../src/follower_state.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"

#include "giant/world/scene.h"

#include <cmath>
#include <map>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    FollowerState followers;
    ai::CommandRegistry commands;
    EditorState state;
    std::map<world::EntityId, float> sizes;
    // The player, as the followers are told of one (none: nobody plays).
    bool playing = false;
    FollowerState::Leader player;
    Fixture() {
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.followers = &followers;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_follower_commands(commands, state);
        connect_walkers(state);
        walkers.size_of = [this](world::EntityId id) {
            const auto it = sizes.find(id);
            return it != sizes.end() ? it->second : 1.0f;
        };
        // (As connect_followers does, with this fixture's player.)
        physics.before_fixed_step = [this, before = std::move(physics.before_fixed_step)](double seconds) {
            followers.update(state.scene, physics, walkers, playing ? &player : nullptr, seconds);
            if (before) before(seconds);
        };
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId create(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // A person-sized box standing on the floor at `size` times its scale.
    world::EntityId person(double x, double z, float size = 1.0f) {
        const world::EntityId id = create({{"shape", "cube"}, {"position", {x, 0.9 * static_cast<double>(size), z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
        if (size != 1.0f) sizes[id] = size;
        return id;
    }
    void floor() { create({{"shape", "plane"}, {"position", {64.0, 0.0, 64.0}}, {"scale", {120.0, 1.0, 120.0}}}); }
    // Time moved on, the map and its searches with it (as main's frames do).
    void steps(double seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 10.0 + 0.5); ++i) {
            nav.follow(state.scene, state.scene.untaken_changes());
            nav.update(state.scene);
            while (nav.building() != 0) { // (a slow build's map keeps up with its clock)
                std::this_thread::yield();
                nav.update(state.scene);
            }
            GIANT_CHECK(run("step_physics", {{"seconds", 0.1}}).ok);
        }
    }
    // Time moved on until `done` (looked at each half second) or `seconds` have gone: what a wait is for, so a
    // test takes the time its world takes and no more (a debug build steps a world many times slower).
    template <typename Done> void until(double seconds, Done done) {
        for (double t = 0.0; t < seconds && !done(); t += 0.5) steps(0.5);
    }
    DVec3 feet(world::EntityId id) const {
        const WalkerState::Walker* w = walkers.find(id);
        return w != nullptr ? w->feet : DVec3{};
    }
    double apart(world::EntityId id, const DVec3& from) const { return std::hypot(feet(id).x - from.x, feet(id).z - from.z); }
};

} // namespace

GIANT_TEST("followers: settings within range; who can follow whom") {
    FollowerState::Settings bad;
    bad.distance = std::nanf("");
    bad.speed = 100.0f;
    bad.run_speed = 0.5f;
    bad.run_from = 0.0f;
    const FollowerState::Settings s = FollowerState::within(bad);
    GIANT_CHECK(s.distance == 1.0f && s.speed == 20.0f && s.run_speed == 20.0f && s.run_from == 1.0f && s.back_off);
    bad.distance = 0.0f; // (never none: it would stand on who it follows)
    GIANT_CHECK(FollowerState::within(bad).distance == 0.25f);
    Fixture f;
    f.floor();
    const world::EntityId a = f.person(30.0, 64.0);
    const world::EntityId fixed = f.create({{"shape", "cube"}, {"position", {40.0, 1.0, 40.0}}});
    GIANT_CHECK(!f.run("follow", {{"id", a}}).ok); // not simulating
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(!f.run("follow", {{"id", 999}}).ok && !f.run("follow", {{"id", fixed}}).ok); // none; has a body
    GIANT_CHECK(!f.run("follow", {{"id", a}, {"leader", a}}).ok && !f.run("follow", {{"id", a}, {"leader", 999}}).ok);
    GIANT_CHECK(!f.run("follow", {{"id", a}, {"distance", -1.0}}).ok && !f.run("follow", {{"id", a}, {"leader", "someone"}}).ok &&
                !f.run("follow", {{"id", a}, {"distance", 0.0}}).ok);
    ai::CommandResult r = f.run("follow", {{"id", a}, {"distance", 2.0}, {"run_from", 5.0}});
    GIANT_CHECK(r.ok && r.value["leader"] == "player" && r.value["distance"] == 2.0f && r.value["run_from"] == 5.0f &&
                r.value["speed"] == 1.4f && r.value["state"] == "waiting");
    // Told again: only what is given changes.
    r = f.run("follow", {{"id", a}, {"leader", fixed}, {"speed", 2.0}, {"back_off", false}});
    GIANT_CHECK(r.ok && r.value["leader"] == fixed && r.value["distance"] == 2.0f && r.value["speed"] == 2.0f &&
                r.value["back_off"] == false);
    r = f.run("get_followers");
    GIANT_CHECK(r.ok && r.value["followers"].size() == 1 && r.value["max"] == 64);
    GIANT_CHECK(!f.run("stop_following", {{"id", fixed}}).ok && f.run("stop_following", {{"id", a}}).ok);
    GIANT_CHECK(f.run("get_followers").value["followers"].empty());
    // Stopping the simulation lets all go.
    GIANT_CHECK(f.run("follow", {{"id", a}}).ok && f.followers.followers().size() == 1);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("get_followers").value["followers"].empty());
}

GIANT_TEST("followers: a person follows the player, stands off, faces them, walks on when they move, runs when far") {
    Fixture f;
    f.floor();
    const world::EntityId a = f.person(30.0, 64.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("follow", {{"id", a}}).ok);
    // Nobody plays: it waits where it is.
    f.steps(1.0);
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::waiting && f.walkers.find(a) == nullptr);
    // The player 20 m off: it comes, and stands off by its width, theirs and a metre (0.25 + 0.3 + 1).
    f.playing = true;
    f.player.feet = {50.0, 0.0, 64.0};
    f.steps(0.5);
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::walking && f.followers.find(a)->running);
    const FollowerState::Follower* fo = f.followers.find(a);
    f.until(12.0, [&] { return fo->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 1.55 * 1.36; });
    GIANT_CHECK(fo->state == FollowerState::State::beside && std::fabs(fo->stand - 1.55) < 0.01);
    GIANT_CHECK(f.apart(a, f.player.feet) < 1.55 * 1.36 && f.apart(a, f.player.feet) > 0.8 && f.feet(a).x < 50.0);
    GIANT_CHECK(f.walkers.find(a)->phase == WalkerState::Phase::arrived);
    // Ran most of the way (well under the 14 s a walk takes), then walked.
    GIANT_CHECK(!fo->running);
    // Few ways asked for: it was not sent again while the player stood.
    const u64 plans = fo->plans;
    GIANT_CHECK(plans >= 1 && plans <= 6);
    f.steps(2.0);
    GIANT_CHECK(fo->plans == plans);
    // The player steps to its side, within where it stands off: it stays, and turns to face them.
    f.player.feet = {f.feet(a).x, 0.0, 64.0 + 1.5};
    f.steps(3.0);
    GIANT_CHECK(fo->plans == plans && std::fabs(f.walkers.find(a)->yaw) < 0.05); // facing +z
    // The player walks off along +z at 1.3 m/s for ten seconds: it keeps up, sent again as they go, never stopped.
    double slowest = 1e9;
    for (int i = 0; i < 100; ++i) {
        f.player.feet.z += 0.13;
        const double before = f.feet(a).z;
        f.steps(0.1);
        if (i > 30) slowest = std::min(slowest, (f.feet(a).z - before) / 0.1);
    }
    GIANT_CHECK(f.apart(a, f.player.feet) < 4.0 && fo->plans > plans + 5 && fo->plans < plans + 25);
    GIANT_CHECK(slowest > 0.5); // (walking all the while: the way it had kept while the next was looked for)
    // Told to follow no more as it walks: it stops where it is, and stays.
    f.player.feet.z += 10.0;
    f.steps(1.0);
    GIANT_CHECK(f.run("stop_following", {{"id", a}}).ok);
    f.steps(1.0);
    const DVec3 stood = f.feet(a);
    f.steps(2.0);
    GIANT_CHECK(f.apart(a, stood) < 0.05 && f.apart(a, f.player.feet) > 5.0);
}

GIANT_TEST("followers: a giant keeps her distance by her size, strides after the player, and follows another entity") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {64.0, 0.0, 64.0}}, {"scale", {900.0, 1.0, 900.0}}}); // room to back off in
    const world::EntityId g = f.person(20.0, 20.0, 40.0f); // 20 m across, striding
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("follow", {{"id", g}}).ok);
    f.playing = true;
    f.player.feet = {110.0, 0.0, 100.0};
    f.steps(0.2);
    const FollowerState::Follower* fo = f.followers.find(g);
    GIANT_CHECK(fo->state == FollowerState::State::walking && f.walkers.find(g) != nullptr && f.walkers.find(g)->striding);
    // Where she stands off: her half width (10 m), the player's, and 40 m.
    GIANT_CHECK(std::fabs(fo->stand - (10.0 + 0.3 + 40.0)) < 0.01);
    f.until(30.0, [&] { return fo->state == FollowerState::State::beside && f.apart(g, f.player.feet) < 50.3 * 1.36; });
    GIANT_CHECK(fo->state == FollowerState::State::beside);
    const double d = f.apart(g, f.player.feet);
    GIANT_CHECK(d > 30.0 && d < 50.3 * 1.36);
    // The player runs to her feet: she does not stay standing over them, she backs off.
    DVec3 stood = f.feet(g);
    for (int i = 0; i < 40; ++i) {
        f.player.feet.x += (stood.x - f.player.feet.x) * 0.2;
        f.player.feet.z += (stood.z - f.player.feet.z) * 0.2;
        f.steps(0.1);
    }
    f.until(15.0, [&] { return f.apart(g, f.player.feet) > 0.55 * 50.3 && fo->state == FollowerState::State::beside; });
    GIANT_CHECK(f.apart(g, f.player.feet) > 0.55 * 50.3 && fo->state == FollowerState::State::beside);
    // Told not to back off, she stands where she is as the player walks up to her.
    GIANT_CHECK(f.run("follow", {{"id", g}, {"back_off", false}}).ok);
    stood = f.feet(g);
    f.player.feet = {stood.x + 8.0, 0.0, stood.z};
    f.steps(5.0);
    GIANT_CHECK(f.apart(g, stood) < 0.5);
    GIANT_CHECK(f.run("follow", {{"id", g}, {"back_off", true}}).ok);
    f.until(15.0, [&] { return f.apart(g, f.player.feet) > 0.55 * 50.3 && fo->state == FollowerState::State::beside; });
    // Grown to twice the size where she stands beside them: where she stands off is twice as far, and she backs off to it.
    f.sizes[g] = 80.0f;
    f.until(25.0, [&] {
        return std::fabs(fo->stand - 100.3) < 0.01 && f.apart(g, f.player.feet) > 0.55 * 100.3 && fo->state == FollowerState::State::beside;
    });
    GIANT_CHECK(std::fabs(fo->stand - 100.3) < 0.01 && f.apart(g, f.player.feet) > 0.55 * 100.3);
    GIANT_CHECK(f.apart(g, f.player.feet) < 100.3 * 1.36 && fo->state == FollowerState::State::beside);
    // Shrunk to a person's size where she stands: she follows as a person does, close by.
    GIANT_CHECK(f.run("follow", {{"id", g}, {"back_off", false}}).ok);
    f.sizes.erase(g);
    stood = f.feet(g);
    f.player.feet = {stood.x + (stood.x < 64.0 ? 12.0 : -12.0), 0.0, stood.z};
    f.until(15.0, [&] { return fo->state == FollowerState::State::beside && f.apart(g, f.player.feet) < 2.2; });
    GIANT_CHECK(fo->state == FollowerState::State::beside && f.apart(g, f.player.feet) < 2.2 && !f.walkers.find(g)->striding);
    // Another follows her, and she the player: a line.
    stood = f.feet(g);
    const world::EntityId b = f.person(stood.x, stood.z - 15.0);
    GIANT_CHECK(f.run("follow", {{"id", b}, {"leader", g}}).ok);
    f.until(15.0, [&] { return f.followers.find(b)->state == FollowerState::State::beside && f.apart(b, f.feet(g)) < 2.2; });
    GIANT_CHECK(f.followers.find(b)->state == FollowerState::State::beside && f.apart(b, f.feet(g)) < 2.2);
    // Her entity gone: the one behind waits, and nothing is sent.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {g}}}).ok);
    f.steps(0.5);
    GIANT_CHECK(f.followers.find(b)->state == FollowerState::State::waiting && f.followers.find(g)->state == FollowerState::State::waiting);
}

GIANT_TEST("followers: ways are asked for within the frame's budget, each in turn; too many are refused") {
    Fixture f;
    f.floor();
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 12; ++i) ids.push_back(f.person(10.0 + 3.0 * i, 20.0));
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    for (const world::EntityId id : ids) GIANT_CHECK(f.run("follow", {{"id", id}}).ok);
    f.playing = true;
    f.player.feet = {64.0, 0.0, 100.0};
    // One frame: two ways asked for, no more.
    f.followers.update(f.state.scene, f.physics, f.walkers, &f.player, 1.0 / 60.0);
    GIANT_CHECK(f.followers.plans() == 2);
    // A second of frames, at 60 a second or 240: 16 ways a second, by the game's time and not by the frame.
    for (int i = 0; i < 30; ++i) f.followers.update(f.state.scene, f.physics, f.walkers, &f.player, 1.0 / 60.0);
    GIANT_CHECK(f.followers.plans() >= 2 + 7 && f.followers.plans() <= 2 + 9);
    for (int i = 0; i < 120; ++i) f.followers.update(f.state.scene, f.physics, f.walkers, &f.player, 1.0 / 240.0);
    // Each has had its turn (twelve asked once: none twice while its way is looked for).
    usize sent = 0;
    for (const FollowerState::Follower& fo : f.followers.followers()) sent += fo.plans == 1 ? 1 : 0;
    GIANT_CHECK(sent == 12 && f.followers.plans() == 12);
    // Time standing still: nothing asked.
    f.player.feet = {20.0, 0.0, 100.0};
    f.followers.update(f.state.scene, f.physics, f.walkers, &f.player, 0.0);
    GIANT_CHECK(f.followers.plans() == 12);
    // They all get there.
    const auto all_beside = [&f] {
        usize there = 0;
        for (const FollowerState::Follower& fo : f.followers.followers()) there += fo.state == FollowerState::State::beside ? 1 : 0;
        return there;
    };
    f.steps(2.0); // (they set off)
    f.until(58.0, [&] { return all_beside() == 12; });
    const usize beside = all_beside();
    GIANT_CHECK(beside == 12); // (those behind the others as near as they get)
    // And once there, standing in a crowd, none asks for a way again while the player stands.
    const u64 asked = f.followers.plans();
    GIANT_CHECK(asked < 200);
    f.steps(3.0);
    GIANT_CHECK(f.followers.plans() == asked);
    // No more than 64.
    FollowerState many;
    for (world::EntityId id = 1; id <= 64; ++id) GIANT_CHECK(many.restore(f.state.scene, f.physics, 1000 + id, 0, {}));
    GIANT_CHECK(!many.restore(f.state.scene, f.physics, 5000, 0, {}) && many.restore(f.state.scene, f.physics, 1001, 7, {}));
    GIANT_CHECK(many.followers().size() == 64 && many.find(1001)->leader == 7);
    // Full of those whose entities are gone: one that is in takes the place of one.
    GIANT_CHECK(many.follow(f.state.scene, f.physics, ids[0], 0, {}).empty() && many.followers().size() == 64 &&
                many.find(ids[0]) != nullptr);
}

GIANT_TEST("followers: one that cannot walk now waits; a way not found is lost and looked for again, not every frame") {
    Fixture f;
    f.floor();
    const world::EntityId a = f.person(30.0, 64.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("follow", {{"id", a}}).ok);
    f.playing = true;
    f.player.feet = {50.0, 0.0, 64.0};
    // Held (a ragdoll, or a loading game still has it to put back): it waits, no walker is made, nothing is asked.
    bool held = true;
    f.followers.busy = [&held](world::EntityId) { return held; };
    f.steps(1.0);
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::waiting && f.walkers.find(a) == nullptr && f.followers.plans() == 0);
    held = false;
    f.steps(3.0);
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::walking && f.feet(a).x > 32.0);
    // Held again as it walks, then not: sent again though its leader has not moved.
    held = true;
    f.steps(0.5);
    GIANT_CHECK(f.walkers.halt(a)); // (as a ragdoll's start stops its walker)
    held = false;
    f.until(12.0, [&] { return f.followers.find(a)->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 2.2; });
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 2.2);
    // Hidden: its walker is let go, and none is made for it while it is (nothing asked, nothing made each frame).
    GIANT_CHECK(f.run("set_entity", {{"id", a}, {"visible", false}}).ok);
    f.steps(0.5);
    const u64 asked = f.followers.plans();
    const usize characters = f.physics.world().characters();
    f.player.feet = {70.0, 0.0, 64.0};
    f.steps(2.0);
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::waiting && f.followers.find(a)->why == "it is hidden");
    GIANT_CHECK(f.walkers.find(a) == nullptr && f.followers.plans() == asked && f.physics.world().characters() == characters);
    GIANT_CHECK(f.run("set_entity", {{"id", a}, {"visible", true}}).ok);
    f.until(20.0, [&] { return f.followers.find(a)->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 2.2; });
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 2.2);
    // The player where no way leads (far off the floor): the way is not found; it is lost, and asks again only
    // every couple of seconds.
    f.player.feet = {400.0, 0.0, 64.0};
    const u64 before = f.followers.plans();
    f.steps(10.0);
    const FollowerState::Follower* fo = f.followers.find(a);
    GIANT_CHECK(fo->state == FollowerState::State::lost || fo->state == FollowerState::State::walking);
    GIANT_CHECK(f.followers.plans() > before && f.followers.plans() <= before + 7); // (every 2 s, and the first)
    // Back where a way leads: it follows again.
    f.player.feet = {60.0, 0.0, 80.0};
    f.until(25.0, [&] { return f.followers.find(a)->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 2.2; });
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::beside && f.apart(a, f.player.feet) < 2.2);
}

GIANT_TEST("followers: one whose leader stands on a floor no way leads to waits under it, asks no more, and sets off as it comes down") {
    Fixture f;
    f.floor();
    const world::EntityId a = f.person(30.0, 64.0);
    world::Entity block;
    block.shape = world::Shape::cube;
    block.body = world::BodyKind::fixed;
    block.transform.position = {50.0, 1.5, 64.0};
    block.transform.scale = {6.0f, 3.0f, 6.0f};
    f.state.scene.add(block);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.playing = true;
    f.player.feet = {50.0, 3.0, 64.0};
    GIANT_CHECK(f.run("follow", {{"id", a}}).ok);
    f.until(30.0, [&] { const WalkerState::Walker* w = f.walkers.find(a); return w != nullptr && f.followers.find(a)->state == FollowerState::State::beside && f.feet(a).x > 44.0; });
    f.steps(3.0);
    const FollowerState::Follower* fo = f.followers.find(a);
    GIANT_CHECK(fo->state == FollowerState::State::beside && fo->why == "as near as it gets" && f.walkers.find(a)->short_of > 2.5 && std::fabs(f.feet(a).y) < 0.2);
    const u64 asked = f.followers.plans();
    f.steps(10.0);
    GIANT_CHECK(f.followers.find(a)->state == FollowerState::State::beside && f.followers.plans() == asked);
    f.player.feet = {60.0, 0.0, 64.0};
    f.until(20.0, [&] { return f.apart(a, f.player.feet) < 2.2; });
    GIANT_CHECK(f.apart(a, f.player.feet) < 2.2);
}

GIANT_TEST("walkers: one afloat over the bed it was sent to has arrived; under a floor in the air it has not") {
    Fixture f;
    register_water_commands(f.commands, f.state);
    f.floor();
    world::Entity deck;
    deck.shape = world::Shape::cube;
    deck.body = world::BodyKind::fixed;
    deck.transform.position = {60.0, 8.9, 50.0};
    deck.transform.scale = {8.0f, 0.2f, 8.0f};
    f.state.scene.add(deck);
    GIANT_CHECK(f.run("create_water", {{"name", "sea"}, {"kind", "sea"}, {"level", 5.0}}).ok);
    const world::EntityId a = f.person(50.0, 50.0), b = f.person(60.0, 50.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.physics.flush(f.state.scene);
    f.steps(0.5);
    for (const world::EntityId id : {a, b}) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", Json::array({id == a ? 50.0 : 60.0, 0, 50})}}).ok); // (up to the surface)
    f.steps(12.0);
    GIANT_CHECK(f.feet(a).y > 2.0 && f.feet(b).y > 2.0);
    GIANT_CHECK(f.run("walk_to", {{"id", a}, {"to", Json::array({50.2, 0, 50})}}).ok && f.run("walk_to", {{"id", b}, {"to", Json::array({60.2, 9, 50})}}).ok);
    f.steps(20.0);
    const WalkerState::Walker *wa = f.walkers.find(a), *wb = f.walkers.find(b);
    GIANT_CHECK(wa->phase == WalkerState::Phase::arrived && wa->short_of == 0.0);
    GIANT_CHECK(wb->phase == WalkerState::Phase::failed && wb->short_of > 2.0);
}
