// Characters: walk, climb steps, stop at walls and steep slopes, jump, ride
// and push, walk on height fields, and carry on through a cleared world.
#include "giant/sim/physics.h"

#include "giant_test.h"

#include <cmath>
#include <numbers>
#include <random>

using namespace giant;
using namespace giant::sim;

namespace {

BodyDesc box(DVec3 at, Vec3 half, Motion motion = Motion::fixed) {
    BodyDesc d;
    d.motion = motion;
    d.position = at;
    d.parts.push_back({BoxShape{half}});
    return d;
}

// The same as its twelve triangles (a modelled one).
BodyDesc mesh_box(DVec3 at, Vec3 half) {
    BodyDesc d;
    d.position = at;
    TriangleShape t;
    constexpr int k_faces[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    for (const auto& f : k_faces) {
        for (const int k : {0, 1, 2, 0, 2, 3}) {
            const int i = f[k];
            t.corners.push_back(static_cast<u32>(t.points.size()));
            t.points.push_back({(i & 1) != 0 ? half.x : -half.x, (i & 2) != 0 ? half.y : -half.y, (i & 4) != 0 ? half.z : -half.z});
        }
    }
    d.parts.push_back({t});
    return d;
}

// A ground whose top is y = 0.
BodyDesc ground() { return box({0.0, -0.5, 0.0}, {100.0f, 0.5f, 100.0f}); }

void run(PhysicsWorld& physics, double seconds) {
    for (int i = 0; i < static_cast<int>(std::lround(seconds * 60.0)); ++i) physics.step(1.0 / 60.0);
}

CharacterState state(const PhysicsWorld& physics, CharacterId id) { return *physics.character_state(id); }

} // namespace

GIANT_TEST("character: stands, walks at its speed, stops; bad descriptions are refused") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    desc.position = {0.0, 0.5, 0.0}; // dropped from half a metre
    const CharacterId player = physics.add_character(desc);
    GIANT_CHECK(player != k_no_character && physics.characters() == 1 && physics.contains_character(player));
    run(physics, 1.0);
    CharacterState s = state(physics, player);
    GIANT_CHECK(s.on_ground && std::fabs(s.position.y) < 0.03 && s.ground != k_no_body);
    // A world at rest: the character's body does not count as awake.
    GIANT_CHECK(physics.stats().active == 0 && physics.stats().characters == 1 && physics.stats().bodies == 1);
    // Walking 1.5 m/s along x for two seconds: about 3 m (it gets going within a frame or two).
    physics.set_character_input(player, {{1.5f, 0.0f, 0.0f}});
    run(physics, 2.0);
    s = state(physics, player);
    GIANT_CHECK(std::fabs(s.position.x - 3.0) < 0.1 && std::fabs(s.position.z) < 0.01 && s.on_ground);
    GIANT_CHECK(std::fabs(s.velocity.x - 1.5f) < 0.05f && std::fabs(s.position.y) < 0.03);
    // Told to stop: stops.
    physics.set_character_input(player, {});
    run(physics, 0.5);
    s = state(physics, player);
    GIANT_CHECK(std::fabs(s.velocity.x) < 0.01f && std::fabs(s.position.x - 3.0) < 0.15);
    // Rays hit its body.
    const auto hit = physics.raycast({s.position.x, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(hit && hit->body == physics.character_body(player) && hit->point.y > 1.7);
    // Bad numbers: refused.
    CharacterDesc bad = desc;
    bad.radius = 1.0f; // wider than tall
    GIANT_CHECK(physics.add_character(bad) == k_no_character);
    bad = desc;
    bad.position.x = std::nan("");
    GIANT_CHECK(physics.add_character(bad) == k_no_character);
    physics.remove_character(player);
    GIANT_CHECK(!physics.contains_character(player) && !physics.character_state(player) &&
                physics.characters() == 0 && physics.character_body(player) == k_no_body);
    run(physics, 0.1); // no character left to step
}

GIANT_TEST("character: one told to slip goes through another who lets it (told to get out of others: any), not through one who does not, one far bigger, or a wall") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    physics.add(box({8.5, 1.0, 0.0}, {0.5f, 1.0f, 5.0f})); // a wall at x = 8
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId walker = physics.add_character(desc);
    desc.position = {1.5, 0.0, 0.0};
    const CharacterId stands = physics.add_character(desc);
    run(physics, 0.5);
    const auto walk = [&](bool slips, double seconds) {
        CharacterInput in;
        in.velocity = {1.5f, 0.0f, 0.0f};
        in.slips = slips;
        physics.set_character_input(walker, in);
        run(physics, seconds);
        return state(physics, walker).position.x;
    };
    const auto let = [&](CharacterId who, bool lets) {
        CharacterInput in;
        in.lets_slip = lets;
        physics.set_character_input(who, in);
    };
    // Nobody told anything: stopped by the one standing, who stays.
    GIANT_CHECK(walk(false, 2.0) < 1.1);
    // Told to slip, the other not letting it: stopped still. Letting it, the walker not told: stopped too.
    GIANT_CHECK(walk(true, 1.0) < 1.1);
    let(stands, true);
    GIANT_CHECK(walk(false, 1.0) < 1.1);
    // Both: through, at its pace, the other where it stood.
    const double from = state(physics, walker).position.x;
    const double through = walk(true, 2.0);
    GIANT_CHECK(through > from + 2.7 && std::fabs(state(physics, stands).position.x - 1.5) < 0.05);
    // ... but not through a wall,
    GIANT_CHECK(walk(true, 4.0) < 7.8);
    // ... nor through one far bigger than itself (more than twice as wide).
    physics.set_character_position(walker, {0.0, 0.0, 3.0});
    desc.position = {2.0, 0.0, 3.0};
    desc.radius = 0.7f;
    desc.height = 3.0f;
    const CharacterId big = physics.add_character(desc);
    let(big, true);
    run(physics, 0.5);
    GIANT_CHECK(walk(true, 2.0) < 1.2);
    // Told to get out of others too, it goes through one who does not let it; not through the far bigger one.
    CharacterInput out;
    out.velocity = {1.5f, 0.0f, 0.0f};
    out.slips = out.gets_out = true;
    physics.set_character_input(walker, out);
    run(physics, 2.0);
    GIANT_CHECK(state(physics, walker).position.x < 1.2);
    let(stands, false);
    physics.set_character_position(walker, {0.0, 0.0, 0.0});
    run(physics, 2.0);
    GIANT_CHECK(state(physics, walker).position.x > 2.7 && std::fabs(state(physics, stands).position.x - 1.5) < 0.05);
    let(stands, true);
    // Told no more while inside another, the two are put apart at once (the caller ends it once clear).
    physics.set_character_position(walker, {1.5, 0.0, 0.3});
    GIANT_CHECK(std::fabs(walk(true, 0.0) - 1.5) < 1e-6);
    CharacterInput stand;
    physics.set_character_input(walker, stand);
    run(physics, 1.0);
    const CharacterState a = state(physics, walker), b = state(physics, stands);
    GIANT_CHECK(std::hypot(a.position.x - b.position.x, a.position.z - b.position.z) > 0.55);
    // One that slips taken away, or the world cleared: the rest meet as before.
    CharacterInput slipping;
    slipping.slips = true;
    physics.set_character_input(walker, slipping);
    physics.remove_character(walker);
    desc = CharacterDesc();
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId other = physics.add_character(desc);
    run(physics, 0.5);
    physics.set_character_input(other, {{1.5f, 0.0f, 0.0f}});
    run(physics, 2.0);
    GIANT_CHECK(state(physics, other).position.x < 1.1);
    slipping.velocity = {1.5f, 0.0f, 0.0f};
    physics.set_character_input(other, slipping);
    physics.clear(); // (characters carry on, the one that slips still slipping)
    physics.add(ground());
    run(physics, 2.0);
    GIANT_CHECK(state(physics, other).position.x > 2.5);
}

GIANT_TEST("character: told to go past one, it goes through that one alone, whether it lets it or not; the rest, a wall and one far bigger stop it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    const auto person = [&](double x, double z) {
        desc.position = {x, 0.0, z};
        return physics.add_character(desc);
    };
    const CharacterId a = person(0.0, 0.0), b = person(1.5, 0.0), third = person(4.0, 0.0);
    run(physics, 0.5);
    const auto send = [&](CharacterId who, float pace, CharacterId past) {
        CharacterInput in;
        in.velocity = {pace, 0.0f, 0.0f};
        in.past = past;
        physics.set_character_input(who, in);
    };
    // Face to face, neither told: they hold each other up. One of them told is enough for both.
    send(a, 1.5f, k_no_character);
    send(b, -1.5f, k_no_character);
    run(physics, 2.0);
    GIANT_CHECK(state(physics, a).position.x < state(physics, b).position.x - 0.5);
    send(a, 1.5f, b);
    run(physics, 1.5);
    GIANT_CHECK(state(physics, a).position.x > state(physics, b).position.x + 1.0);
    // The third is not the one named.
    run(physics, 3.0);
    GIANT_CHECK(state(physics, a).position.x < 3.5 && std::fabs(state(physics, third).position.x - 4.0) < 0.05);
    // One named that is gone, or itself, is nobody.
    physics.remove_character(b);
    run(physics, 0.5);
    send(a, 1.5f, a);
    run(physics, 0.5);
    GIANT_CHECK(state(physics, a).position.x < 3.5);
    // The world cleared, it still goes past the one named; a wall stops it.
    send(a, 1.5f, third);
    physics.clear();
    physics.add(ground());
    physics.add(box({8.5, 1.0, 0.0}, {0.5f, 1.0f, 5.0f}));
    run(physics, 5.0);
    GIANT_CHECK(state(physics, a).position.x > 7.0 && state(physics, a).position.x < 7.8);
    // One far bigger is not gone through; and told no more, the next one met stops it.
    physics.set_character_position(a, {0.0, 0.0, 3.0});
    const CharacterId next = person(1.5, 0.0);
    desc.radius = 0.7f;
    desc.height = 3.0f;
    const CharacterId big = person(2.0, 3.0);
    send(a, 1.5f, big);
    run(physics, 2.0);
    GIANT_CHECK(state(physics, a).position.x < 1.2);
    physics.set_character_position(a, {0.0, 0.0, 0.0});
    send(a, 1.5f, k_no_character);
    run(physics, 2.0);
    GIANT_CHECK(state(physics, a).position.x < 1.1 && std::fabs(state(physics, next).position.x - 1.5) < 0.05);
}

GIANT_TEST("character: told to go past one no more while still in it, the two drift apart, neither flung out, and stop each other again once clear") {
    JobSystem jobs(2);
    for (const float into : {0.0f, 0.1f, 0.3f, 0.5f}) {
        for (const bool wall : {false, true}) {
            PhysicsWorld physics(jobs);
            physics.add(ground());
            if (wall) physics.add(box({1.5, 1.0, 0.85}, {5.0f, 1.0f, 0.5f})); // (right beside them)
            CharacterDesc desc;
            const CharacterId a = physics.add_character(desc);
            desc.position = {1.5, 0.0, 0.0};
            const CharacterId b = physics.add_character(desc);
            run(physics, 0.2);
            CharacterInput in;
            in.velocity = {1.5f, 0.0f, 0.0f};
            in.past = b;
            physics.set_character_input(a, in);
            for (int k = 0; k < 120 && state(physics, a).position.x < 1.5 - static_cast<double>(into); ++k) physics.step(1.0 / 60.0);
            physics.set_character_input(a, {});
            double fastest = 0.0, apart = 0.0;
            DVec3 at = state(physics, a).position, by = state(physics, b).position;
            for (int k = 0; k < 180; ++k) {
                physics.step(1.0 / 60.0);
                const DVec3 to = state(physics, a).position, gone = state(physics, b).position;
                if (k > 6) fastest = std::max({fastest, 60.0 * std::hypot(to.x - at.x, to.z - at.z), 60.0 * std::hypot(gone.x - by.x, gone.z - by.z)}); // (its own pace run out)
                at = to;
                by = gone;
            }
            apart = std::hypot(at.x - by.x, at.z - by.z);
            if (!(fastest < 0.8 && apart > 0.58)) std::printf("    let go %.1f m short of its middle%s: at most %.2f m/s, %.2f m apart\n", static_cast<double>(into), wall ? " by a wall" : "", fastest, apart);
            GIANT_CHECK(fastest < 0.8 && apart > 0.58 && apart < 0.75);
            // Clear of it, it is stopped by it as ever.
            in.velocity = {at.x < by.x ? 1.5f : -1.5f, 0.0f, 0.0f};
            in.past = k_no_character;
            physics.set_character_input(a, in);
            run(physics, 1.0);
            GIANT_CHECK((state(physics, a).position.x < state(physics, b).position.x) == (at.x < by.x));
        }
    }
}

GIANT_TEST("character: two let go in each other by an edge: the one with the drop behind it stays, the other goes") {
    JobSystem jobs(2);
    for (const double edge : {0.06, 0.1, 0.15, 0.25}) {
        for (const double into : {0.02, 0.15, 0.3}) {
            PhysicsWorld physics(jobs);
            physics.add(box({-5.0, 4.5, 0.0}, {5.0f, 0.5f, 5.0f})); // (a deck 5 m up, its edge at x 0)
            CharacterDesc desc;
            desc.position = {-edge - into - 1.5, 5.0, 0.0};
            const CharacterId a = physics.add_character(desc);
            desc.position = {-edge, 5.0, 0.0};
            const CharacterId b = physics.add_character(desc);
            run(physics, 0.2);
            CharacterInput in;
            in.velocity = {1.5f, 0.0f, 0.0f};
            in.past = b;
            physics.set_character_input(a, in);
            for (int k = 0; k < 120 && state(physics, a).position.x < -edge - into - 0.05; ++k) physics.step(1.0 / 60.0);
            in.velocity = {};
            physics.set_character_input(a, in);
            run(physics, 0.2);
            physics.set_character_input(a, {});
            run(physics, 3.0);
            const CharacterState p = state(physics, a), q = state(physics, b);
            const double apart = std::hypot(p.position.x - q.position.x, p.position.z - q.position.z);
            if (!(p.position.y > 4.9 && q.position.y > 4.9 && apart > 0.58)) std::printf("    edge %.2f into %.2f: at heights %.2f %.2f, %.2f m apart\n", edge, into, p.position.y, q.position.y, apart);
            GIANT_CHECK(p.position.y > 4.9 && q.position.y > 4.9 && apart > 0.58);
        }
    }
}

GIANT_TEST("character: walks up a step, not up a wall; down a step without leaving the ground") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 0.3 m step at x = 2 (a platform to x = 6), then a 2 m wall at x = 10 beyond its end.
    physics.add(box({4.0, 0.15, 0.0}, {2.0f, 0.15f, 5.0f}));
    physics.add(box({10.5, 1.0, 0.0}, {0.5f, 1.0f, 5.0f}));
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId player = physics.add_character(desc);
    physics.set_character_input(player, {{2.0f, 0.0f, 0.0f}});
    run(physics, 2.0); // 4 m: up onto the step
    CharacterState s = state(physics, player);
    GIANT_CHECK(s.position.x > 3.5 && std::fabs(s.position.y - 0.3) < 0.03 && s.on_ground);
    // On, off the far side (down 0.3 m: rounding the edge, not falling off
    // it), into the wall.
    int off_ground = 0;
    for (int i = 0; i < 4 * 60; ++i) {
        physics.step(1.0 / 60.0);
        if (!state(physics, player).on_ground) ++off_ground;
    }
    s = state(physics, player);
    GIANT_CHECK(off_ground <= 3 && std::fabs(s.position.y) < 0.03);
    GIANT_CHECK(std::fabs(s.position.x - (10.0 - desc.radius)) < 0.05 && std::fabs(s.velocity.x) < 0.05f);
}

GIANT_TEST("character: walks up modelled stairs as up ones of blocks, met at a slant too, whatever their steps' height; not up ones as steep as a ladder") {
    int lost = 0, walks = 0;
    const auto climbs = [&](float radius, float rise, float tread, float slant, int steps) {
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        physics.add(ground());
        for (int k = 0; k < steps; ++k) {
            const float top = rise * static_cast<float>(k + 1);
            physics.add(mesh_box({8.0 + static_cast<double>(tread) * k, static_cast<double>(top) * 0.5, 0.0}, {5.0f, top * 0.5f, 40.0f}));
        }
        CharacterDesc desc;
        desc.radius = radius;
        desc.position = {2.0, 0.01, 0.0};
        const CharacterId player = physics.add_character(desc);
        const float a = slant * std::numbers::pi_v<float> / 180.0f;
        physics.set_character_input(player, {{1.5f * std::cos(a), 0.0f, 1.5f * std::sin(a)}});
        const double end = static_cast<double>(rise) * steps - 0.05;
        for (int i = 0; i < 700 && state(physics, player).position.y < end; ++i) physics.step(1.0 / 60.0);
        return state(physics, player).position.y >= end;
    };
    for (const float radius : {0.25f, 0.3f}) {
        for (const float rise : {0.18f, 0.25f, 0.3f, 0.35f}) { // (as high as it is wide: met right at the hull's side)
            for (int slant = -60; slant <= 60; slant += 15) {
                ++walks;
                if (climbs(radius, rise, 0.3f, static_cast<float>(slant), 5)) continue;
                if (lost++ < 10) std::printf("  %.2f m wide, steps of %.2f m met at %d degrees: not climbed\n", static_cast<double>(radius), static_cast<double>(rise), slant);
            }
        }
    }
    std::printf("  %d of %d stairs not climbed\n", lost, walks);
    GIANT_CHECK(lost == 0);
    // (Jolt's own step takes lower or higher ones as steep; right at the hull's side there is only ours.)
    for (const float slant : {0.0f, 30.0f}) GIANT_CHECK(!climbs(0.3f, 0.3f, 0.05f, slant, 8));
    // Onto a block with hardly more room over it than it is high itself.
    for (const float turn : {0.0f, 45.0f}) {
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        physics.add(ground());
        BodyDesc block = mesh_box({3.0, 0.15, 0.0}, {1.0f, 0.15f, 1.0f});
        block.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turn * std::numbers::pi_v<float> / 180.0f);
        physics.add(block);
        physics.add(mesh_box({5.0, 0.3 + 1.89 + 0.5, 0.0}, {4.0f, 0.5f, 5.0f}));
        const CharacterId player = physics.add_character(CharacterDesc{});
        physics.set_character_input(player, {{1.5f, 0.0f, 0.0f}});
        run(physics, 4.0);
        GIANT_CHECK(state(physics, player).position.x > 4.5);
    }
}

GIANT_TEST("character: met by several faces at once over a step's edge (a doorway's posts and lintel, a wall on it), at any slant") {
    // (Asked whether there is room up there, it may be told no more than once: Jolt says so only in a build that checks.)
    int stood = 0, walks = 0;
    for (const float rise : {0.15f, 0.3f, 0.38f}) {
        for (u32 n = 0; n < 24; ++n) {
            std::mt19937 rng(900 + n);
            const auto any = [&](float lo, float hi) { return lo + (hi - lo) * static_cast<float>(rng() % 100001u) / 100000.0f; };
            JobSystem jobs(1);
            PhysicsWorld physics(jobs);
            physics.add(ground());
            // A house's front as one mesh: its floor, two posts, a lintel over them, and a wall across behind.
            BodyDesc front;
            TriangleShape faces;
            const auto add = [&](const Vec3& lo, const Vec3& hi) {
                const BodyDesc one = mesh_box({}, {0.5f * (hi.x - lo.x), 0.5f * (hi.y - lo.y), 0.5f * (hi.z - lo.z)});
                for (const Vec3& q : std::get<TriangleShape>(one.parts.front().shape).points) {
                    faces.corners.push_back(static_cast<u32>(faces.points.size()));
                    faces.points.push_back({q.x + 0.5f * (lo.x + hi.x), q.y + 0.5f * (lo.y + hi.y), q.z + 0.5f * (lo.z + hi.z)});
                }
            };
            add({0.0f, -0.5f, -3.0f}, {5.0f, rise, 3.0f});
            // (Lifted over the step its head just touches the lintel, its shoulder a post.)
            for (int k = 0; k < 7; ++k) {
                const float z = -3.0f + 0.9f * static_cast<float>(k), gap = any(0.6f, 0.75f);
                add({0.0f, rise, z}, {0.2f, rise + 3.0f, z + 0.9f - gap});
            }
            add({0.0f, any(2.17f, 2.23f), -3.0f}, {0.2f, rise + 3.0f, 3.0f});
            add({0.9f, rise, -3.0f}, {1.1f, rise + 3.0f, 3.0f});
            front.parts.push_back({faces});
            front.position = {3.0, 0.0, 0.0};
            front.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, any(-0.8f, 0.8f));
            physics.add(front);
            std::vector<CharacterId> who;
            for (int k = 0; k < 8; ++k) {
                CharacterDesc desc;
                const float x = any(0.0f, 1.0f), z = -2.1f + 0.6f * static_cast<float>(k) + any(-0.1f, 0.1f);
                desc.position = {static_cast<double>(x) - 1.0, 0.01, static_cast<double>(z)};
                who.push_back(physics.add_character(desc));
                const float aside = any(-0.5f, 0.5f);
                physics.set_character_input(who.back(), {{1.5f, 0.0f, aside}});
            }
            run(physics, 4.0);
            for (const CharacterId id : who) {
                ++walks;
                const DVec3 at = state(physics, id).position;
                stood += at.y > -0.05 && at.y < static_cast<double>(rise) + 0.1 && std::fabs(at.x) < 12.0 ? 1 : 0;
            }
        }
    }
    GIANT_CHECK(stood == walks);
}

GIANT_TEST("character: people of all sizes met on narrow stairs by others coming down: nobody is flung over them") {
    double fastest = 0.0;
    int up = 0;
    for (const float rise : {0.33f, 0.35f, 0.36f, 0.38f}) {
        for (u32 n = 0; n < 12; ++n) {
            std::mt19937 rng(150 + n);
            const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
            JobSystem jobs(1);
            PhysicsWorld physics(jobs);
            physics.add(ground());
            for (int k = 0; k < 8; ++k) {
                const float top = rise * static_cast<float>(k + 1);
                physics.add(mesh_box({13.0 + 0.3 * k, 0.5 * static_cast<double>(top), 0.0}, {10.0f, 0.5f * top, 2.0f}));
            }
            for (const double side : {-2.05, 2.05}) physics.add(mesh_box({5.0, 3.0, side}, {12.0f, 3.0f, 0.05f}));
            struct One {
                CharacterId id = 0;
                DVec3 at{};
            };
            std::vector<One> who;
            const auto put = [&](const DVec3& at, float size, const Vec3& pace) {
                CharacterDesc desc;
                desc.height = 1.8f * size;
                desc.radius = 0.3f * size;
                desc.step_height = 0.4f * size;
                desc.position = at;
                who.push_back({physics.add_character(desc), at});
                physics.set_character_input(who.back().id, {pace});
            };
            const double top = 8.0 * static_cast<double>(rise);
            for (int k = 0; k < 40; ++k) {
                const double r = any(0.0, 1.0);
                put({1.8 - 0.85 * (k / 4), 0.01, -1.2 + 0.8 * (k % 4)}, r < 0.3 ? 0.6f : r < 0.5 ? 1.25f : 1.0f, {1.5f, 0.0f, static_cast<float>(any(-0.2, 0.2))});
            }
            for (int k = 0; k < 14; ++k) put({6.2 + 0.8 * (k / 4), top + 0.01, -1.2 + 0.8 * (k % 4)}, 1.0f, {-1.5f, 0.0f, 0.0f});
            for (int i = 0; i < 480; ++i) {
                physics.step(1.0 / 60.0);
                for (One& o : who) {
                    const DVec3 now = state(physics, o.id).position;
                    fastest = std::max(fastest, std::hypot(now.x - o.at.x, now.z - o.at.z) * 60.0);
                    o.at = now;
                }
            }
            for (usize k = 0; k < 40; ++k) up += who[k].at.y > top - 0.1 ? 1 : 0;
        }
    }
    std::printf("  the fastest %.1f m/s; %d got up past them\n", fastest, up);
    GIANT_CHECK(fastest < 4.5);
}

GIANT_TEST("character: at a block's edge or corner, at any size, it goes no faster than it walks") {
    for (const float size : {1.0f, 10.0f}) {
        for (const float high : {0.2f, 0.38f, 0.5f}) {
            for (const float turn : {0.0f, 30.0f, 45.0f}) {
                JobSystem jobs(1);
                PhysicsWorld physics(jobs);
                const double s = static_cast<double>(size);
                physics.add(box({0.0, -0.5 * s, 0.0}, {100.0f * size, 0.5f * size, 100.0f * size}));
                BodyDesc block = mesh_box({3.0 * s, 0.5 * static_cast<double>(high) * s, 0.0}, {size, 0.5f * high * size, size});
                block.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turn * std::numbers::pi_v<float> / 180.0f);
                physics.add(block);
                CharacterDesc desc;
                desc.height = 1.8f * size;
                desc.radius = 0.3f * size;
                desc.step_height = 0.4f * size;
                desc.position = {0.0, 0.01 * s, 0.0};
                const CharacterId player = physics.add_character(desc);
                const float pace = 1.5f * size;
                physics.set_character_input(player, {{pace, 0.0f, 0.0f}});
                float fastest = 0.0f;
                for (int i = 0; i < 240; ++i) {
                    physics.step(1.0 / 60.0);
                    const CharacterState at = state(physics, player);
                    fastest = std::max(fastest, std::hypot(at.velocity.x, at.velocity.z));
                }
                GIANT_CHECK(fastest < 2.0f * pace); // (a step up takes it on farther than a stride, that moment)
                if (!(fastest < 2.0f * pace)) std::printf("  size %.0f, %.2f m, %.0f degrees: %.2f m/s of %.2f\n", s, static_cast<double>(high), static_cast<double>(turn), static_cast<double>(fastest), static_cast<double>(pace));
            }
        }
    }
}

GIANT_TEST("character: walks up a gentle slope, slides back off a steep one") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // Ramps rising along +x from x = 1: 30 degrees at z = 0, 65 at z = 20.
    const auto ramp = [&](double degrees, double z) {
        const double a = degrees * std::numbers::pi / 180.0;
        BodyDesc d = box({}, {5.0f, 0.5f, 3.0f});
        // Turned about z; its top surface's low edge at (1, 0).
        const float h = static_cast<float>(a * 0.5);
        d.rotation = {0.0f, 0.0f, std::sin(h), std::cos(h)};
        d.position = {1.0 + 5.0 * std::cos(a) + 0.5 * std::sin(a), 5.0 * std::sin(a) - 0.5 * std::cos(a), z};
        physics.add(d);
    };
    ramp(30.0, 0.0);
    ramp(65.0, 20.0);
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId gentle = physics.add_character(desc);
    desc.position = {0.0, 0.0, 20.0};
    const CharacterId steep = physics.add_character(desc);
    for (const CharacterId c : {gentle, steep}) physics.set_character_input(c, {{2.0f, 0.0f, 0.0f}});
    run(physics, 3.0);
    const CharacterState g = state(physics, gentle);
    const CharacterState t = state(physics, steep);
    // Up the 30 degree ramp: 6 m of 2 m/s along it climbs past 2 m.
    GIANT_CHECK(g.on_ground && g.position.y > 2.0 && g.position.x > 4.0);
    // Held at the foot of the 65 degree one.
    GIANT_CHECK(t.position.y < 0.3 && t.position.x < 1.5);
}

GIANT_TEST("character: jumps (once, a press just before landing counts) and lands") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    const CharacterId player = physics.add_character(desc);
    run(physics, 0.2);
    physics.jump(player, 5.0f);
    double top = 0.0;
    for (int i = 0; i < 60; ++i) {
        physics.step(1.0 / 60.0);
        top = std::max(top, state(physics, player).position.y);
    }
    // v²/2g = 1.27 m.
    GIANT_CHECK(std::fabs(top - 25.0 / (2.0 * 9.81)) < 0.08);
    run(physics, 1.0);
    GIANT_CHECK(state(physics, player).on_ground && state(physics, player).position.y < 0.03);
    // Once: no second jump without another press.
    top = 0.0;
    for (int i = 0; i < 60; ++i) {
        physics.step(1.0 / 60.0);
        top = std::max(top, state(physics, player).position.y);
    }
    GIANT_CHECK(top < 0.03);
    // Pressed a tenth of a second before landing: jumps on landing.
    physics.set_character_position(player, {0.0, 1.0, 0.0});
    bool pressed = false;
    bool jumped = false;
    for (int i = 0; i < 90; ++i) {
        const CharacterState s = state(physics, player);
        if (!pressed && s.velocity.y < 0.0f && s.position.y < 0.45) {
            physics.jump(player, 5.0f);
            pressed = true;
        }
        physics.step(1.0 / 60.0);
        jumped = jumped || (pressed && state(physics, player).velocity.y > 3.0f);
    }
    GIANT_CHECK(pressed && jumped);
    // Under a ceiling 2.2 m up: the head stops it at 0.4 m, and it comes
    // straight back down (no hanging there).
    run(physics, 2.0);
    physics.add(box({0.0, 2.7, 0.0}, {3.0f, 0.5f, 3.0f}));
    physics.jump(player, 5.0f);
    top = 0.0;
    double back = -1.0;
    for (int i = 0; i < 60; ++i) {
        physics.step(1.0 / 60.0);
        const CharacterState s = state(physics, player);
        top = std::max(top, s.position.y);
        if (back < 0.0 && i > 3 && s.on_ground) back = i / 60.0;
    }
    GIANT_CHECK(top < 0.45 && top > 0.3 && back > 0.0 && back < 0.6);
}

// Where it is on a deck at `at`, turned by `yaw`.
DVec3 aboard(const DVec3& p, const DVec3& at, double yaw) {
    const double x = p.x - at.x, z = p.z - at.z;
    return {x * std::cos(yaw) - z * std::sin(yaw), p.y - at.y, x * std::sin(yaw) + z * std::cos(yaw)};
}
Quat turned(double yaw) { return {0.0f, static_cast<float>(std::sin(0.5 * yaw)), 0.0f, static_cast<float>(std::cos(0.5 * yaw))}; }
Part block(Vec3 half, Vec3 at) {
    Part p;
    p.shape = BoxShape{half};
    p.offset = at;
    return p;
}

GIANT_TEST("character stress: steps on what moves (a boat's, a lift's) are climbed as on still ground, whichever way it goes") {
    struct Goes {
        double speed, spin, rise;
    };
    constexpr float k_tread = 0.3f;
    constexpr int k_steps = 5;
    int still = 0; // steps of the clock it takes where nothing moves
    for (const Goes& g : {Goes{0.0, 0.0, 0.0}, Goes{1.0, 0.0, 0.0}, Goes{3.0, 0.0, 0.0}, Goes{8.0, 0.2, 0.0}, Goes{20.0, 0.0, 0.0}, Goes{0.0, 0.0, 2.0}, Goes{0.0, 0.0, -2.0}, Goes{8.0, 0.0, 1.0}}) {
        for (const float riser : {0.17f, 0.3f}) {
            for (int way = 0; way < 4; ++way) {
                JobSystem jobs(1);
                PhysicsWorld physics(jobs);
                BodyDesc deck;
                deck.motion = Motion::kinematic;
                deck.parts.push_back(block({6.0f, 0.1f, 3.0f}, {0.0f, -0.1f, 0.0f}));
                for (int i = 0; i < k_steps; ++i) {
                    const float top = riser * static_cast<float>(i + 1), from = 1.0f + k_tread * static_cast<float>(i);
                    deck.parts.push_back(block({0.5f * (6.0f - from), 0.5f * top, 3.0f}, {0.5f * (6.0f + from), 0.5f * top, 0.0f}));
                }
                const BodyId boat = physics.add(deck);
                CharacterDesc desc;
                desc.position = {-1.0 + 0.03 * way, 0.02, 0.0};
                const CharacterId id = physics.add_character(desc);
                DVec3 at{};
                double yaw = 0.0;
                int up = 0;
                const double to = way * std::numbers::pi / 2.0;
                for (int i = 0; i < 360 && up == 0; ++i) {
                    const double on = std::min(1.0, i / 60.0) / 60.0; // a second to come to speed
                    at.x += g.speed * std::cos(to) * on;
                    at.z += g.speed * std::sin(to) * on;
                    at.y += g.rise * on;
                    yaw += g.spin * on;
                    physics.move_kinematic(boat, at, turned(yaw));
                    if (i == 90) GIANT_CHECK(state(physics, id).on_ground);
                    if (i > 90) physics.set_character_input(id, {{static_cast<float>(1.4 * std::cos(yaw)), 0.0f, static_cast<float>(-1.4 * std::sin(yaw))}});
                    physics.step(1.0 / 60.0);
                    const DVec3 p = aboard(state(physics, id).position, at, yaw);
                    if (p.x > 1.0 + static_cast<double>(k_tread) * k_steps && std::fabs(p.y - static_cast<double>(riser) * k_steps) < 0.05) up = i;
                }
                if (g.speed == 0.0 && g.rise == 0.0) still = std::max(still, up);
                GIANT_CHECK(up > 0 && up <= still + 6);
            }
        }
    }
}

GIANT_TEST("character stress: a crowd walking and hopping about a railed deck under way, turning too, stays aboard and out of each other") {
    for (const double speed : {3.0, 20.0}) {
        for (const double spin : {0.0, 0.3}) {
            JobSystem jobs(1);
            PhysicsWorld physics(jobs);
            BodyDesc deck;
            deck.motion = Motion::kinematic;
            deck.parts.push_back(block({5.0f, 0.1f, 3.0f}, {0.0f, -0.1f, 0.0f}));
            for (const float side : {-1.0f, 1.0f}) {
                deck.parts.push_back(block({5.0f, 0.5f, 0.05f}, {0.0f, 0.5f, 3.0f * side}));
                deck.parts.push_back(block({0.05f, 0.5f, 3.0f}, {5.0f * side, 0.5f, 0.0f}));
            }
            const BodyId boat = physics.add(deck);
            std::vector<CharacterId> who;
            std::vector<double> way(24, 0.0);
            for (int i = 0; i < 24; ++i) {
                CharacterDesc desc;
                desc.position = {-4.0 + (i % 6) * 1.5, 0.02, -2.0 + (i / 6) * 1.3};
                who.push_back(physics.add_character(desc));
            }
            std::mt19937 random(5);
            DVec3 at{};
            double yaw = 0.0, overlap = 0.0, out = 0.0, height = 0.0;
            for (int i = 0; i < 900; ++i) {
                const double on = std::min(1.0, i / 120.0) / 60.0;
                at.x += speed * on;
                yaw += spin * on;
                physics.move_kinematic(boat, at, turned(yaw));
                for (std::size_t k = 0; k < who.size(); ++k) {
                    if (i % 90 == static_cast<int>(k)) way[k] = static_cast<double>(random() % 628u) * 0.01;
                    physics.set_character_input(who[k], {{static_cast<float>(1.4 * std::cos(way[k] - yaw)), 0.0f, static_cast<float>(1.4 * std::sin(way[k] - yaw))}});
                }
                // (Every other one hops about as well.)
                if (i > 120 && i % 41 == 0) {
                    for (std::size_t k = static_cast<std::size_t>(i / 41) % 2; k < who.size(); k += 2) physics.jump(who[k], 2.5f);
                }
                physics.step(1.0 / 60.0);
                for (std::size_t k = 0; k < who.size(); ++k) {
                    const DVec3 mine = state(physics, who[k]).position, p = aboard(mine, at, yaw);
                    out = std::max({out, std::fabs(p.x) - 4.65, std::fabs(p.z) - 2.65});
                    height = std::max(height, std::fabs(p.y));
                    for (std::size_t j = 0; j < k; ++j) {
                        const DVec3 other = state(physics, who[j]).position;
                        overlap = std::max(overlap, 0.6 - std::hypot(mine.x - other.x, mine.z - other.z));
                    }
                }
            }
            GIANT_CHECK(out < 0.05 && height < 1.0 && overlap < 0.1);
        }
    }
}

GIANT_TEST("character: a deck that runs under a fixed wall leaves who stands on it standing before that") {
    for (const double speed : {2.0, 10.0, 20.0}) {
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        const BodyId boat = physics.add(box({0.0, -0.1, 0.0}, {20.0f, 0.1f, 3.0f}, Motion::kinematic));
        physics.add(box({10.05, 1.55, 0.0}, {0.05f, 1.5f, 5.0f})); // its near face at x = 10, over the deck
        CharacterDesc desc;
        desc.position = {0.0, 0.02, 0.0};
        const CharacterId id = physics.add_character(desc);
        run(physics, 0.5);
        DVec3 at{0.0, -0.1, 0.0};
        while (at.x < 18.0) {
            at.x += speed / 60.0;
            physics.move_kinematic(boat, at, {});
            physics.step(1.0 / 60.0);
            GIANT_CHECK(state(physics, id).position.x < 9.71);
        }
        GIANT_CHECK(state(physics, id).position.x > 9.6 && state(physics, id).on_ground);
    }
}

GIANT_TEST("character: aboard, who steps second is not shoved; held by a wall one stands still; nobody ashore is run into; a fast plate throws, a slow lift does not") {
    // One walks up against another who stands, on a deck at 8 m/s: as far as on still ground, whoever was there first.
    for (const double speed : {8.0, -8.0}) {
        double went[2][2] = {};
        for (int moving = 0; moving < 2; ++moving) {
            for (int first = 0; first < 2; ++first) {
                JobSystem jobs(1);
                PhysicsWorld physics(jobs);
                const BodyId boat = physics.add(box({0.0, -0.1, 0.0}, {10.0f, 0.1f, 3.0f}, Motion::kinematic));
                CharacterDesc desc;
                CharacterId walks = k_no_character, stands = k_no_character;
                for (int k = 0; k < 2; ++k) {
                    desc.position = {k == first ? -1.0 : 1.0, 0.02, 0.0};
                    (k == first ? walks : stands) = physics.add_character(desc);
                }
                DVec3 at{0.0, -0.1, 0.0};
                for (int i = 0; i < 300; ++i) {
                    at.x += moving != 0 ? speed * std::min(1.0, i / 60.0) / 60.0 : 0.0;
                    physics.move_kinematic(boat, at, {});
                    if (i == 90) physics.set_character_input(walks, {{1.4f, 0.0f, 0.0f}});
                    physics.step(1.0 / 60.0);
                }
                went[moving][first] = state(physics, stands).position.x - at.x;
            }
        }
        for (int first = 0; first < 2; ++first) GIANT_CHECK(std::fabs(went[1][first] - went[0][first]) < 0.1);
    }
    for (const double speed : {0.5, 1.0, 4.0}) {
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        const BodyId boat = physics.add(box({0.0, -0.1, 0.0}, {30.0f, 0.1f, 3.0f}, Motion::kinematic));
        physics.add(box({2.0, 1.55, 0.0}, {0.5f, 1.5f, 5.0f}));
        // ... and one who stands on a quay beside it, in the way of another aboard.
        physics.add(box({0.0, -0.1, 8.0}, {30.0f, 0.1f, 5.0f}));
        CharacterDesc desc;
        desc.position = {1.0, 0.02, -1.0};
        const CharacterId held = physics.add_character(desc);
        desc.position = {1.0, 0.02, 3.1};
        const CharacterId ashore = physics.add_character(desc);
        desc.position = {-0.5, 0.02, 2.8};
        const CharacterId aboard_near = physics.add_character(desc);
        DVec3 at{0.0, -0.1, 0.0};
        double shakes = 0.0, overlap = 0.0;
        const DVec3 quay = state(physics, ashore).position;
        for (int i = 0; i < static_cast<int>(240.0 / std::min(speed, 1.0)); ++i) {
            at.x += speed / 60.0;
            physics.move_kinematic(boat, at, {});
            const double was = state(physics, held).position.x;
            physics.step(1.0 / 60.0);
            if (at.x > 1.5 && at.x < 15.0) shakes = std::max(shakes, std::fabs(state(physics, held).position.x - was));
            const DVec3 near_by = state(physics, aboard_near).position, other = state(physics, ashore).position;
            overlap = std::max(overlap, 0.6 - std::hypot(near_by.x - other.x, near_by.z - other.z));
        }
        const DVec3 stayed = state(physics, ashore).position;
        GIANT_CHECK(shakes < 0.002 && overlap < 0.03 && std::hypot(stayed.x - quay.x, stayed.z - quay.z) < 0.05);
    }
    for (const double speed : {2.0, 10.0}) { // up for 0.3 s, and stops
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        const BodyId plate = physics.add(box({0.0, -0.1, 0.0}, {2.0f, 0.1f, 2.0f}, Motion::kinematic));
        const CharacterId id = physics.add_character({});
        run(physics, 0.3);
        double y = -0.1, most = 0.0;
        for (int i = 0; i < 90; ++i) {
            if (i < 18) y += speed / 60.0;
            physics.move_kinematic(plate, {0.0, y, 0.0}, {});
            physics.step(1.0 / 60.0);
            most = std::max(most, state(physics, id).position.y - y - 0.1);
        }
        GIANT_CHECK(speed < 3.0 ? most < 0.02 : most > 3.0);
    }
    { // A deck taken away under people close together at 8 m/s: all fly on alike.
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        physics.add(ground());
        const BodyId boat = physics.add(box({0.0, 1.9, 0.0}, {10.0f, 0.1f, 3.0f}, Motion::kinematic));
        std::vector<CharacterId> who;
        for (int i = 0; i < 6; ++i) {
            CharacterDesc desc;
            desc.position = {0.7 * i, 2.02, 0.0};
            who.push_back(physics.add_character(desc));
        }
        DVec3 at{0.0, 1.9, 0.0};
        for (int i = 0; i < 90; ++i) {
            at.x += 8.0 * std::min(1.0, i / 60.0) / 60.0;
            physics.move_kinematic(boat, at, {});
            physics.step(1.0 / 60.0);
        }
        std::vector<double> left;
        for (const CharacterId id : who) left.push_back(state(physics, id).position.x);
        physics.remove(boat);
        run(physics, 0.5);
        for (std::size_t k = 0; k < who.size(); ++k) GIANT_CHECK(state(physics, who[k]).position.x - left[k] > 2.5);
    }
    // A light box stood on off its middle lies about as it did.
    JobSystem jobs(1);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    BodyDesc light = box({0.0, 0.25, 0.0}, {0.5f, 0.25f, 0.5f}, Motion::dynamic);
    light.mass = 40.0f;
    const BodyId crate = physics.add(light);
    CharacterDesc desc;
    desc.position = {0.2, 0.52, 0.1};
    const CharacterId on = physics.add_character(desc);
    run(physics, 10.0);
    GIANT_CHECK(std::hypot(physics.state(crate)->position.x, physics.state(crate)->position.z) < 0.2 && state(physics, on).position.y > 0.45);
}

GIANT_TEST("character: rides a moving platform, pushes a crate, walks on a height field") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A kinematic platform, top at y = 0.5, moving 1 m/s along z.
    const BodyId platform = physics.add(box({0.0, 0.25, 0.0}, {1.5f, 0.25f, 1.5f}, Motion::kinematic));
    CharacterDesc desc;
    desc.position = {0.0, 0.6, 0.0};
    const CharacterId rider = physics.add_character(desc);
    run(physics, 0.3);
    GIANT_CHECK(state(physics, rider).on_ground && state(physics, rider).ground == platform);
    DVec3 at{0.0, 0.25, 0.0};
    for (int i = 0; i < 60; ++i) {
        at.z += 1.0 / 60.0;
        physics.move_kinematic(platform, at, {});
        physics.step(1.0 / 60.0);
    }
    CharacterState s = state(physics, rider);
    GIANT_CHECK(std::fabs(s.position.z - at.z) < 0.1 && std::fabs(s.position.y - 0.5) < 0.05);
    // Walking into a 20 kg crate pushes it.
    BodyDesc light = box({10.0, 0.5, 0.0}, {0.5f, 0.5f, 0.5f}, Motion::dynamic);
    light.mass = 20.0f;
    const BodyId crate = physics.add(light);
    desc.position = {8.0, 0.0, 0.0};
    const CharacterId pusher = physics.add_character(desc);
    run(physics, 0.5);
    physics.set_character_input(pusher, {{1.5f, 0.0f, 0.0f}});
    run(physics, 3.0);
    GIANT_CHECK(physics.state(crate)->position.x > 11.0);
    // A height field: a 64 m tile, a gentle hill; walking across it stays on it.
    BodyDesc hill;
    hill.position = {0.0, 0.0, 200.0};
    HeightShape h;
    h.samples = 33;
    h.spacing = 2.0f;
    for (u32 j = 0; j < h.samples; ++j) {
        for (u32 i = 0; i < h.samples; ++i) {
            h.heights.push_back(3.0f * std::sin(static_cast<float>(i) * 0.2f) * std::cos(static_cast<float>(j) * 0.15f));
        }
    }
    hill.parts.push_back({h});
    physics.add(hill);
    desc.position = {4.0, 5.0, 230.0};
    const CharacterId walker = physics.add_character(desc);
    run(physics, 1.0);
    physics.set_character_input(walker, {{3.0f, 0.0f, 0.0f}});
    int airborne = 0;
    for (int i = 0; i < 8 * 60; ++i) {
        physics.step(1.0 / 60.0);
        if (!state(physics, walker).on_ground) ++airborne;
    }
    s = state(physics, walker);
    GIANT_CHECK(s.position.x > 25.0 && airborne < 10);
    // Its feet on the hill (the sampled heights, between two of them).
    const double i = s.position.x / 2.0;
    const double j = (s.position.z - 200.0) / 2.0;
    const double surface = 3.0 * std::sin(i * 0.2) * std::cos(j * 0.15);
    GIANT_CHECK(std::fabs(surface - s.position.y) < 0.1);
}

GIANT_TEST("character: carries on through a cleared world; falling things land on it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    desc.position = {5.0, 3.0, 0.0};
    const CharacterId player = physics.add_character(desc);
    run(physics, 0.1);
    const DVec3 before = state(physics, player).position;
    physics.clear();
    GIANT_CHECK(physics.contains_character(player) && physics.size() == 0);
    GIANT_CHECK(std::fabs(state(physics, player).position.y - before.y) < 1e-6);
    physics.add(ground());
    run(physics, 2.0);
    GIANT_CHECK(state(physics, player).on_ground && std::fabs(state(physics, player).position.y) < 0.03);
    // A ball dropped on its head rests on (or rolls off) it, never through it.
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.position = {5.0, 4.0, 0.0};
    ball.parts.push_back({SphereShape{0.2f}});
    const BodyId b = physics.add(ball);
    // Over its head (within its radius) the ball is never lower than the top of it.
    bool above = true;
    for (int i = 0; i < 90; ++i) {
        physics.step(1.0 / 60.0);
        const BodyState s = *physics.state(b);
        const double off = std::hypot(s.position.x - 5.0, s.position.z);
        if (off < 0.25) above = above && s.position.y > 1.8 + 0.15;
    }
    GIANT_CHECK(above);
}

GIANT_TEST("character: walks with a crate on its head; its body is its own; huge numbers are held in") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    const CharacterId player = physics.add_character(desc);
    run(physics, 0.2);
    // A 20 kg crate dropped onto its head rests there, and does not pin it.
    BodyDesc crate = box({0.0, 2.6, 0.0}, {0.2f, 0.2f, 0.2f}, Motion::dynamic);
    crate.mass = 20.0f;
    const BodyId c = physics.add(crate);
    run(physics, 1.0);
    GIANT_CHECK(physics.state(c)->position.y > 1.8 + 0.15);
    physics.set_character_input(player, {{1.0f, 0.0f, 0.0f}});
    run(physics, 1.0);
    GIANT_CHECK(state(physics, player).position.x > 0.8);
    // Its body cannot be taken away or moved as a body.
    const BodyId body = physics.character_body(player);
    physics.remove(body);
    physics.set_transform(body, {50.0, 0.0, 0.0}, {});
    physics.set_velocity(body, {10.0f, 0.0f, 0.0f}, {});
    run(physics, 0.1);
    GIANT_CHECK(physics.contains(body) && physics.size() == 2);
    // Far-fetched speeds: refused or held to 100 m/s, never a broken world.
    physics.set_character_input(player, {{1e30f, 0.0f, 0.0f}});
    GIANT_CHECK(std::fabs(state(physics, player).velocity.x - 1.0f) < 0.05f); // refused: kept walking
    physics.set_character_input(player, {});
    physics.jump(player, 1e30f);
    run(physics, 0.05);
    GIANT_CHECK(state(physics, player).velocity.y <= 100.0f && state(physics, player).velocity.y > 50.0f);
    // Falling with nothing below: no faster than 100 m/s.
    physics.clear();
    run(physics, 20.0);
    GIANT_CHECK(state(physics, player).velocity.y >= -100.01f);
    // Held: it stays put; a jump pressed then is gone by the time it is let go.
    physics.add(ground());
    physics.set_character_position(player, {0.0, 0.0, 0.0});
    run(physics, 0.3);
    physics.hold_character(player, true);
    physics.jump(player, 5.0f);
    run(physics, 1.0);
    GIANT_CHECK(state(physics, player).held && std::fabs(state(physics, player).position.y) < 0.03);
    physics.hold_character(player, false);
    run(physics, 0.5);
    GIANT_CHECK(state(physics, player).position.y < 0.03);
    // A step as high as itself: refused.
    desc.step_height = 1.0f;
    GIANT_CHECK(physics.add_character(desc) == k_no_character);
}

GIANT_TEST("character: climbs a wall walked into, pulls itself up onto its top; not when told not to") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 4 m block (top y = 4) from x = 2 to x = 6.
    const BodyId block = physics.add(box({4.0, 2.0, 0.0}, {2.0f, 2.0f, 3.0f}));
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId walker = physics.add_character(desc);
    run(physics, 0.3);
    // Not climbing: it stops at the wall.
    physics.set_character_input(walker, {{1.5f, 0.0f, 0.0f}});
    run(physics, 2.0);
    CharacterState s = state(physics, walker);
    GIANT_CHECK(!s.climbing && s.on_ground && std::fabs(s.position.y) < 0.05 && s.position.x < 1.75);
    // Climbing: up the wall at climb speed (2 m/s), held against it.
    CharacterInput in{{1.5f, 0.0f, 0.0f}};
    in.climb = true;
    physics.set_character_input(walker, in);
    run(physics, 0.5);
    s = state(physics, walker);
    GIANT_CHECK(s.climbing && s.wall == block && s.wall_normal.x < -0.99f && !s.mantling);
    GIANT_CHECK(s.position.y > 0.4 && s.position.y < 1.2 && s.position.x > 1.6 && s.position.x < 1.75);
    // On to the top: up over the edge, standing on the block.
    bool mantled = false;
    for (int i = 0; i < 2 * 60; ++i) {
        physics.step(1.0 / 60.0);
        mantled = mantled || state(physics, walker).mantling;
    }
    s = state(physics, walker);
    GIANT_CHECK(mantled && !s.climbing && !s.mantling);
    GIANT_CHECK(std::fabs(s.position.y - 4.0) < 0.05 && s.position.x > 2.2 && s.on_ground && s.ground == block);
    // Walking along the top on (climb still asked): it walks, it does not climb anything.
    run(physics, 1.0);
    s = state(physics, walker);
    GIANT_CHECK(s.position.x > 3.5 && std::fabs(s.position.y - 4.0) < 0.05 && !s.climbing);
}

GIANT_TEST("character: climbs across and down a wall; lets go on the ground, jumping off, or told to") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 20 m wall (no top in reach) facing -x at x = 2.
    physics.add(box({2.5, 10.0, 0.0}, {0.5f, 10.0f, 20.0f}));
    CharacterDesc desc;
    const CharacterId climber = physics.add_character(desc);
    run(physics, 0.3);
    CharacterInput in{{1.5f, 0.0f, 0.0f}};
    in.climb = true;
    physics.set_character_input(climber, in);
    run(physics, 3.0); // to the wall (x = 1.7) in a second, then up 1.5 m/s
    CharacterState s = state(physics, climber);
    GIANT_CHECK(s.climbing && s.position.y > 2.0 && s.position.y < 3.5);
    const double high = s.position.y;
    // Across (along z) at climb speed, holding its height.
    in.velocity = {0.0f, 0.0f, 3.0f};
    physics.set_character_input(climber, in);
    run(physics, 1.0);
    s = state(physics, climber);
    GIANT_CHECK(s.climbing && std::fabs(s.position.y - high) < 0.05 && std::fabs(s.position.z - 2.0) < 0.15);
    GIANT_CHECK(s.position.x > 1.6 && s.position.x < 1.75);
    // Still (no input): hangs there.
    in.velocity = {};
    physics.set_character_input(climber, in);
    run(physics, 1.0);
    s = state(physics, climber);
    GIANT_CHECK(s.climbing && std::fabs(s.position.y - high) < 0.05);
    // Down (away from it) to the ground: lets go there, standing.
    in.velocity = {-1.5f, 0.0f, 0.0f};
    physics.set_character_input(climber, in);
    run(physics, 0.5);
    GIANT_CHECK(state(physics, climber).climbing && state(physics, climber).position.y < high - 0.5);
    run(physics, 3.0);
    s = state(physics, climber);
    GIANT_CHECK(!s.climbing && s.on_ground && std::fabs(s.position.y) < 0.05 && s.position.x < 1.0);
    // Back up, then a jump: pushed off, away from the wall, falling to the ground.
    in.velocity = {1.5f, 0.0f, 0.0f};
    physics.set_character_input(climber, in);
    run(physics, 3.0);
    GIANT_CHECK(state(physics, climber).climbing);
    physics.jump(climber, 5.0f);
    physics.step(1.0 / 60.0);
    s = state(physics, climber);
    GIANT_CHECK(!s.climbing && s.velocity.x < -1.0f);
    in.velocity = {};
    physics.set_character_input(climber, in);
    run(physics, 3.0);
    s = state(physics, climber);
    GIANT_CHECK(!s.climbing && s.on_ground && std::fabs(s.position.y) < 0.05 && s.position.x < 1.4);
    // Up again, then told not to climb: it lets go and falls.
    in.velocity = {1.5f, 0.0f, 0.0f};
    physics.set_character_input(climber, in);
    run(physics, 2.0);
    GIANT_CHECK(state(physics, climber).climbing && state(physics, climber).position.y > 2.0);
    in.climb = false;
    physics.set_character_input(climber, in);
    run(physics, 0.1);
    GIANT_CHECK(!state(physics, climber).climbing);
    run(physics, 2.0);
    GIANT_CHECK(state(physics, climber).on_ground && std::fabs(state(physics, climber).position.y) < 0.05);
}

GIANT_TEST("character: carried by a moving body (a hand), released falls; the body gone lets it go") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    const BodyId hand = physics.add(box({0.0, -0.1, 0.0}, {0.6f, 0.1f, 0.6f}, Motion::kinematic));
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId player = physics.add_character(desc);
    run(physics, 0.2);
    // Refused: no such character, no such body, a character's own body.
    GIANT_CHECK(!physics.carry_character(player + 100, hand));
    GIANT_CHECK(!physics.carry_character(player, BodyId{0x00ff0001u}));
    const CharacterId other = physics.add_character([&] {
        CharacterDesc d = desc;
        d.position = {5.0, 0.0, 0.0};
        return d;
    }());
    GIANT_CHECK(!physics.carry_character(player, physics.character_body(other)));
    GIANT_CHECK(physics.carry_character(player, hand));
    GIANT_CHECK(state(physics, player).carrier == hand);
    // Lifted 30 m and turned a quarter about y, the player 2 m off the hand's
    // middle along x: held where it was against the hand.
    physics.set_character_position(player, {2.0, 0.0, 0.0});
    GIANT_CHECK(state(physics, player).carrier == k_no_body); // put somewhere: no longer carried
    GIANT_CHECK(physics.carry_character(player, hand));
    // Its input is left aside while carried.
    physics.set_character_input(player, {{3.0f, 0.0f, 0.0f}});
    physics.jump(player, 5.0f);
    const double turn = 0.5 * std::numbers::pi;
    for (int i = 1; i <= 120; ++i) {
        const double t = i / 120.0;
        const double a = 0.5 * turn * t;
        physics.move_kinematic(hand, {0.0, -0.1 + 30.0 * t, 0.0},
                               {0.0f, static_cast<float>(std::sin(a)), 0.0f, static_cast<float>(std::cos(a))});
        physics.step(1.0 / 60.0);
    }
    // The hand held still (a kinematic body keeps the speed it was last moved at).
    const Quat held{0.0f, static_cast<float>(std::sin(0.5 * turn)), 0.0f, static_cast<float>(std::cos(0.5 * turn))};
    for (int i = 0; i < 6; ++i) {
        physics.move_kinematic(hand, {0.0, 29.9, 0.0}, held);
        physics.step(1.0 / 60.0);
    }
    CharacterState s = state(physics, player);
    // A quarter turn about y takes +x to -z; held up in the air, not on the ground.
    GIANT_CHECK(s.carrier == hand && std::fabs(s.position.y - 30.0) < 0.05 && !s.on_ground);
    GIANT_CHECK(std::fabs(s.position.x) < 0.05 && std::fabs(s.position.z + 2.0) < 0.05);
    GIANT_CHECK(std::fabs(s.velocity.y) < 0.05f);
    // Released: falls to the ground.
    physics.release_character(player);
    GIANT_CHECK(state(physics, player).carrier == k_no_body);
    physics.set_character_input(player, {});
    run(physics, 4.0);
    s = state(physics, player);
    GIANT_CHECK(s.on_ground && std::fabs(s.position.y) < 0.05);
    // Carried again, the hand rising; the hand removed: let go, falling.
    for (int i = 0; i < 6; ++i) { // back down under it, held there
        physics.move_kinematic(hand, {0.0, -0.1, 0.0}, {});
        physics.step(1.0 / 60.0);
    }
    GIANT_CHECK(physics.carry_character(player, hand));
    for (int i = 1; i <= 60; ++i) {
        physics.move_kinematic(hand, {0.0, -0.1 + 10.0 * i / 60.0, 0.0}, {});
        physics.step(1.0 / 60.0);
    }
    GIANT_CHECK(state(physics, player).position.y > 9.0);
    physics.remove(hand);
    physics.step(1.0 / 60.0);
    GIANT_CHECK(state(physics, player).carrier == k_no_body && state(physics, player).velocity.y > 9.0f);
    run(physics, 4.0); // up on its way (it was carried up), then down
    s = state(physics, player);
    GIANT_CHECK(s.on_ground && std::fabs(s.position.y) < 0.05);
}

GIANT_TEST("character: takes hold of what leans out over it and stops it head first") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A ball 7 m across, its middle 3 m up: its underside leans out over one who walks at it, who is
    // stopped head first 0.69 m short of it at chest height (further than the chest's 0.65 m to take hold).
    BodyDesc ball;
    ball.parts.push_back({SphereShape{3.5f}, {}, {}});
    ball.position = {0.0, 3.0, 0.0};
    physics.add(ball);
    CharacterDesc desc;
    desc.position = {0.0, 0.0, -8.0};
    const CharacterId climber = physics.add_character(desc);
    run(physics, 0.3);
    CharacterInput in;
    in.velocity = {0.0f, 0.0f, 2.0f};
    in.climb = true;
    physics.set_character_input(climber, in);
    // (Up and out round its underside: at some time it is climbing a metre and more up.)
    bool climbed = false;
    for (int i = 0; i < 300 && !climbed; ++i) {
        physics.step(1.0 / 60.0);
        const CharacterState s = state(physics, climber);
        climbed = s.climbing && s.position.y > 1.0;
    }
    GIANT_CHECK(climbed);
}

GIANT_TEST("character: a kinematic body sent somewhere is there after the frame's steps and stands, however many they are") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    const BodyId hand = physics.add(box({0.0, 5.0, 0.0}, {0.6f, 0.1f, 0.6f}, Motion::kinematic));
    // A frame of three steps: it goes there over the three, no further.
    physics.move_kinematic(hand, {0.5, 5.0, 0.0}, {});
    GIANT_CHECK(physics.step(3.0 / 60.0) == 3);
    GIANT_CHECK(std::fabs(physics.state(hand)->position.x - 0.5) < 1e-3);
    // Not sent again: it stays, frame after frame.
    physics.step(2.0 / 60.0);
    GIANT_CHECK(std::fabs(physics.state(hand)->position.x - 0.5) < 1e-3);
    // Sent on every frame of two steps (a game at 30 frames a second): where it was sent each time.
    for (int i = 1; i <= 30; ++i) {
        physics.move_kinematic(hand, {0.5 + 0.2 * i, 5.0, 0.0}, {});
        physics.step(2.0 / 60.0);
        GIANT_CHECK(std::fabs(physics.state(hand)->position.x - (0.5 + 0.2 * i)) < 1e-3);
    }
    // One standing on it, free, stays over the same spot of it (it moves at one speed over a
    // frame's steps).
    const BodyId raft = physics.add(box({20.0, 0.25, 0.0}, {1.5f, 0.25f, 1.5f}, Motion::kinematic));
    CharacterDesc on;
    on.position = {20.0, 0.6, 0.0};
    const CharacterId rider = physics.add_character(on);
    for (int i = 0; i < 20; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.character_state(rider)->on_ground && physics.character_state(rider)->ground == raft);
    for (int i = 1; i <= 30; ++i) {
        physics.move_kinematic(raft, {20.0 + 0.05 * i, 0.25, 0.0}, {});
        physics.step(2.0 / 60.0);
    }
    GIANT_CHECK(std::fabs(physics.character_state(rider)->position.x - 21.5) < 0.1);
    // Sent, then put elsewhere before any step ran: it is where it was put, standing.
    physics.move_kinematic(raft, {40.0, 0.25, 0.0}, {});
    GIANT_CHECK(physics.step(0.001) == 0);
    physics.set_transform(raft, {60.0, 0.25, 0.0}, {});
    physics.set_velocity(raft, {}, {});
    physics.step(1.0 / 60.0);
    GIANT_CHECK(std::fabs(physics.state(raft)->position.x - 60.0) < 1e-3 && length(physics.state(raft)->linear_velocity) < 1e-3f);
    // Sent twice before a step, and removed before one: nothing goes wrong.
    physics.move_kinematic(hand, {0.0, 5.0, 0.0}, {});
    physics.move_kinematic(hand, {1.0, 5.0, 0.0}, {});
    physics.step(1.0 / 60.0);
    GIANT_CHECK(std::fabs(physics.state(hand)->position.x - 1.0) < 1e-3);
    physics.move_kinematic(hand, {2.0, 5.0, 0.0}, {});
    physics.remove(hand);
    physics.step(2.0 / 60.0);
    GIANT_CHECK(!physics.contains(hand));
}

GIANT_TEST("character: a jump into a wall is a jump; no room over a ledge, no pulling up; a moving ledge is followed") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 4 m wall at x = 2 (top y = 4).
    physics.add(box({4.0, 2.0, 0.0}, {2.0f, 2.0f, 3.0f}));
    CharacterDesc desc;
    desc.position = {1.0, 0.0, 0.0};
    const CharacterId jumper = physics.add_character(desc);
    CharacterInput in{{1.5f, 0.0f, 0.0f}};
    in.climb = true;
    physics.set_character_input(jumper, in);
    physics.step(1.0 / 60.0);
    // Walking into it and jumping in the same step: up about 1.3 m, never pushed back.
    physics.jump(jumper, 5.0f);
    double top = 0.0;
    double least_x = 10.0;
    for (int i = 0; i < 30; ++i) {
        physics.step(1.0 / 60.0);
        top = std::max(top, state(physics, jumper).position.y);
        least_x = std::min(least_x, state(physics, jumper).position.x);
    }
    GIANT_CHECK(top > 0.9 && least_x > 0.95);
    physics.remove_character(jumper);

    // A lid over the ledge, set back 0.5 m from its edge (0.5 m of room on
    // top; a ray up from where it would stand misses it, its body would
    // not): it climbs up but never pulls itself up into it.
    physics.add(box({4.25, 4.75, -20.0}, {1.75f, 0.25f, 3.0f}));
    physics.add(box({4.0, 2.0, -20.0}, {2.0f, 2.0f, 3.0f}));
    desc.position = {0.5, 0.0, -20.0};
    const CharacterId blocked = physics.add_character(desc);
    physics.set_character_input(blocked, in);
    bool mantled = false;
    for (int i = 0; i < 5 * 60; ++i) {
        physics.step(1.0 / 60.0);
        mantled = mantled || state(physics, blocked).mantling;
    }
    GIANT_CHECK(!mantled && state(physics, blocked).position.y < 3.5);
    physics.remove_character(blocked);

    // A kinematic block (top y = 3) sliding along z at 1 m/s: climbed and
    // pulled up onto, the character ends standing on it.
    const BodyId moving = physics.add(box({4.0, 1.5, 40.0}, {2.0f, 1.5f, 4.0f}, Motion::kinematic));
    desc.position = {1.0, 0.0, 40.0};
    const CharacterId rider = physics.add_character(desc);
    physics.set_character_input(rider, in);
    DVec3 at{4.0, 1.5, 40.0};
    mantled = false;
    for (int i = 0; i < 3 * 60; ++i) {
        at.z += 1.0 / 60.0;
        physics.move_kinematic(moving, at, {});
        physics.step(1.0 / 60.0);
        mantled = mantled || state(physics, rider).mantling;
    }
    physics.set_character_input(rider, {});
    for (int i = 0; i < 30; ++i) {
        at.z += 1.0 / 60.0;
        physics.move_kinematic(moving, at, {});
        physics.step(1.0 / 60.0);
    }
    const CharacterState s = state(physics, rider);
    GIANT_CHECK(mantled && s.on_ground && s.ground == moving && std::fabs(s.position.y - 3.0) < 0.05);
    GIANT_CHECK(std::fabs(s.position.z - at.z) < 1.0 && s.position.x > 2.1);
}

GIANT_TEST("character: put back moving keeps moving; takes hold of a wall it faces, not of the air") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    const BodyId block = physics.add(box({4.0, 2.0, 0.0}, {2.0f, 2.0f, 3.0f})); // its -x face at x = 2
    CharacterDesc desc;
    desc.position = {-10.0, 3.0, 0.0};
    const CharacterId c = physics.add_character(desc);
    // Falling at 4 m/s and drifting +z: it goes on so (the next step's speed follows on).
    physics.set_character_velocity(c, {0.0f, -4.0f, 1.0f});
    physics.step(1.0 / 60.0);
    CharacterState s = state(physics, c);
    GIANT_CHECK(s.position.y < 3.0 - 4.0 / 60.0 + 0.01 && s.position.z > 0.01);
    physics.set_character_velocity(c, {std::nanf(""), 0.0f, 0.0f}); // bad numbers: nothing
    physics.set_character_velocity(c, {0.0f, -1e6f, 0.0f});         // past the top speed: at it
    GIANT_CHECK(state(physics, c).velocity.y > -1e5f);
    // On the wall it faces: held there, climbing (as walked into).
    physics.set_character_position(c, {1.65, 1.0, 0.0});
    GIANT_CHECK(!physics.take_hold(c, {0.0f, 0.0f, 1.0f})); // nothing that way
    GIANT_CHECK(physics.take_hold(c, {-1.0f, 0.0f, 0.0f}));
    s = state(physics, c);
    GIANT_CHECK(s.climbing && s.wall == block && s.wall_normal.x < -0.99f);
    CharacterInput in;
    in.climb = true;
    physics.set_character_input(c, in);
    run(physics, 0.5);
    s = state(physics, c);
    GIANT_CHECK(s.climbing && std::fabs(s.position.y - 1.0) < 0.1); // still on it, not fallen
    // Out in the open: nothing to hold.
    physics.set_character_position(c, {-20.0, 1.0, 0.0});
    GIANT_CHECK(!physics.take_hold(c, {-1.0f, 0.0f, 0.0f}));
}

GIANT_TEST("character: put back walking up a step with its measured speed, it walks on rather than jumping") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId c = physics.add_character(desc);
    run(physics, 0.3);
    GIANT_CHECK(state(physics, c).on_ground);
    // A rise as a step up measures (4.5 m/s up) while standing: not thrown up.
    physics.set_character_velocity(c, {3.0f, 4.5f, 0.0f});
    physics.set_character_input(c, {{3.0f, 0.0f, 0.0f}});
    double highest = 0.0;
    for (int i = 0; i < 30; ++i) {
        physics.step(1.0 / 60.0);
        highest = std::max(highest, state(physics, c).position.y);
    }
    GIANT_CHECK(highest < 0.05 && state(physics, c).on_ground);
    // Huge but finite: the top speed, not none.
    physics.set_character_position(c, {0.0, 20.0, 0.0});
    physics.set_character_velocity(c, {1e20f, 0.0f, 0.0f});
    GIANT_CHECK(state(physics, c).velocity.x > 10.0f);
}

GIANT_TEST("character: made again at another size where it stands, moving as it was, pushed out of what it now reaches") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    desc.user = 7;
    const CharacterId c = physics.add_character(desc);
    physics.set_character_input(c, {{2.0f, 0.0f, 0.0f}});
    run(physics, 0.5);
    const CharacterState before = state(physics, c);
    GIANT_CHECK(before.on_ground && before.velocity.x > 1.5f);
    const BodyId old_body = physics.character_body(c);
    CharacterDesc big = desc;
    big.height = 5.4f;
    big.radius = 0.9f;
    big.step_height = 1.2f;
    big.position = {100.0, 50.0, 0.0}; // (left out)
    big.user = 9;                      // (left out)
    GIANT_CHECK(physics.reshape_character(c, big));
    const CharacterState after = state(physics, c);
    GIANT_CHECK(std::fabs(after.position.x - before.position.x) < 1e-6 && std::fabs(after.position.y - before.position.y) < 1e-6);
    const CharacterDesc now = *physics.character_desc(c);
    GIANT_CHECK(now.height == 5.4f && now.radius == 0.9f && now.step_height == 1.2f && now.user == 7);
    GIANT_CHECK(physics.character_body(c) != old_body && !physics.is_character_body(old_body) &&
                physics.is_character_body(physics.character_body(c)));
    GIANT_CHECK(physics.user(physics.character_body(c)) == 7);
    GIANT_CHECK(physics.characters() == 1);
    // It walks on, on the ground.
    run(physics, 0.5);
    const CharacterState later = state(physics, c);
    GIANT_CHECK(later.on_ground && later.position.x > after.position.x + 0.7 && std::fabs(later.position.y) < 0.05);
    // A ray meets it at its new height.
    const auto hit = physics.raycast({later.position.x - 5.0, 4.5, 0.0}, {1.0f, 0.0f, 0.0f}, 10.0);
    GIANT_CHECK(hit && hit->user == 7);
    // Not a description, or not a character: as it was.
    CharacterDesc bad = big;
    bad.step_height = 5.0f;
    GIANT_CHECK(!physics.reshape_character(c, bad));
    GIANT_CHECK(!physics.reshape_character(c + 100, big));
    GIANT_CHECK(physics.character_desc(c)->height == 5.4f);
}

GIANT_TEST("character: one grown over another standing by it has them pushed apart") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId grown = physics.add_character(desc);
    desc.position = {1.0, 0.0, 0.0};
    const CharacterId by = physics.add_character(desc);
    run(physics, 0.3);
    CharacterDesc big;
    big.height = 5.4f;
    big.radius = 1.2f;
    big.step_height = 1.2f;
    big.mass = 2000.0f;
    GIANT_CHECK(physics.reshape_character(grown, big));
    run(physics, 1.0);
    const CharacterState a = state(physics, grown), b = state(physics, by);
    GIANT_CHECK(b.position.x - a.position.x > 1.45); // their radii, a little under
    GIANT_CHECK(b.position.x - a.position.x < 1.8);  // and no further: being pushed out is no speed of its own
    GIANT_CHECK(a.on_ground && b.on_ground && std::fabs(a.position.y) < 0.05 && std::fabs(b.position.y) < 0.05);
}

GIANT_TEST("character: growing a little at a time beside a wall it is pushed off it, and does not slide on") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    physics.add(box({2.0, 5.0, 0.0}, {0.5f, 5.0f, 10.0f})); // its face at x = 1.5
    CharacterDesc desc;
    desc.position = {1.0, 0.0, 0.0};
    const CharacterId c = physics.add_character(desc);
    run(physics, 0.3);
    CharacterDesc now = desc;
    for (int i = 0; i < 60; ++i) { // to 3.3 times its size over two seconds
        now.radius *= 1.02f;
        now.height *= 1.02f;
        GIANT_CHECK(physics.reshape_character(c, now));
        run(physics, 2.0 / 60.0);
    }
    run(physics, 1.0);
    const CharacterState s = state(physics, c);
    // Off the wall by its radius, and no more than a little further.
    GIANT_CHECK(s.position.x < 1.5 - static_cast<double>(now.radius) + 0.05);
    GIANT_CHECK(s.position.x > 1.5 - static_cast<double>(now.radius) - 0.3);
    GIANT_CHECK(s.on_ground && std::fabs(s.velocity.x) < 0.05f);
}

GIANT_TEST("character: stands still on a slope it can walk, kinematic or fixed; no creeping down it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // 34 degree ramps (as a giant's instep), one fixed, one kinematic (her foot as a body), rising along +x.
    const auto ramp = [&](double z, Motion motion) {
        const double a = 34.0 * std::numbers::pi / 180.0;
        BodyDesc d = box({}, {5.0f, 0.5f, 3.0f}, motion);
        const float h = static_cast<float>(a * 0.5);
        d.rotation = {0.0f, 0.0f, std::sin(h), std::cos(h)};
        d.position = {1.0 + 5.0 * std::cos(a) + 0.5 * std::sin(a), 5.0 * std::sin(a) - 0.5 * std::cos(a), z};
        return physics.add(d);
    };
    ramp(0.0, Motion::fixed);
    ramp(20.0, Motion::kinematic);
    CharacterDesc desc;
    std::vector<CharacterId> on;
    for (const double z : {0.0, 20.0}) {
        desc.position = {4.0, 3.0, z}; // dropped onto it halfway up
        on.push_back(physics.add_character(desc));
    }
    run(physics, 1.0);
    std::vector<CharacterState> was;
    for (const CharacterId c : on) was.push_back(state(physics, c));
    run(physics, 5.0);
    for (usize i = 0; i < on.size(); ++i) {
        const CharacterState s = state(physics, on[i]);
        GIANT_CHECK(was[i].on_ground && s.on_ground && !s.on_steep);
        GIANT_CHECK(std::fabs(s.position.x - was[i].position.x) < 0.03 && std::fabs(s.position.y - was[i].position.y) < 0.03);
    }
}

GIANT_TEST("character: climbing, gets up onto a ledge too high to step, its face low and its top a walkable slope") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 1.2 m face at x = 2 (a giant's toes), its top rising back at 34 degrees from there (her instep):
    // one body of two parts, as her foot is one.
    const double a = 34.0 * std::numbers::pi / 180.0;
    const float h = static_cast<float>(a * 0.5);
    BodyDesc foot;
    foot.position = {4.0, 0.6, 0.0};
    foot.parts.push_back({BoxShape{{2.0f, 0.6f, 3.0f}}});
    foot.parts.push_back({BoxShape{{4.0f, 0.5f, 3.0f}},
                          {static_cast<float>(-2.0 + 4.0 * std::cos(a) + 0.5 * std::sin(a)),
                           static_cast<float>(0.6 + 4.0 * std::sin(a) - 0.5 * std::cos(a)), 0.0f},
                          {0.0f, 0.0f, std::sin(h), std::cos(h)}});
    const BodyId slope = physics.add(foot);
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 0.0};
    const CharacterId walker = physics.add_character(desc);
    run(physics, 0.3);
    // Not climbing: stopped at the face.
    physics.set_character_input(walker, {{1.5f, 0.0f, 0.0f}});
    run(physics, 2.0);
    CharacterState s = state(physics, walker);
    GIANT_CHECK(s.position.y < 0.1 && s.position.x < 1.75);
    // Climbing: up onto it, then walking on up the slope.
    CharacterInput in{{1.5f, 0.0f, 0.0f}};
    in.climb = true;
    physics.set_character_input(walker, in);
    bool up = false;
    for (int i = 0; i < 3 * 60 && !up; ++i) {
        physics.step(1.0 / 60.0);
        s = state(physics, walker);
        up = s.on_ground && !s.climbing && !s.mantling && s.position.y > 1.15 && s.position.x > 2.0;
    }
    GIANT_CHECK(up && s.ground == slope);
    run(physics, 1.0);
    s = state(physics, walker);
    GIANT_CHECK(s.on_ground && s.position.y > 1.5);
}

GIANT_TEST("character: rolls off a box's edge it stands on past; climbing, no vault onto a table past its leg or partway up steep stairs") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 2 m block to x = 2: a character put down with its middle 0.15 m past the edge falls off.
    physics.add(box({0.0, 1.0, 0.0}, {2.0f, 1.0f, 2.0f}));
    CharacterDesc desc;
    desc.position = {2.15, 2.05, 0.0};
    const CharacterId edge = physics.add_character(desc);
    run(physics, 2.0);
    CharacterState s = state(physics, edge);
    GIANT_CHECK(s.position.y < 0.1 && s.on_ground);
    physics.remove_character(edge);
    // A table at z = 10: a 0.1 m leg at x = 2, its top (0.76 m, 0.05 thick) reaching on to x = 3.
    physics.add(box({2.05, 0.355, 10.0}, {0.05f, 0.355f, 0.05f}));
    physics.add(box({2.5, 0.735, 10.0}, {0.5f, 0.025f, 0.6f}));
    desc.position = {0.5, 0.0, 10.0};
    const CharacterId diner = physics.add_character(desc);
    CharacterInput in{{1.5f, 0.0f, 0.0f}};
    in.climb = true;
    physics.set_character_input(diner, in);
    bool mantled = false;
    for (int i = 0; i < 2 * 60; ++i) {
        physics.step(1.0 / 60.0);
        mantled = mantled || state(physics, diner).mantling;
    }
    GIANT_CHECK(!mantled && state(physics, diner).position.y < 0.3);
    physics.remove_character(diner);
    // Stairs at z = 20 (0.2 m rise, 0.2 m run, from x = 1): run up with climb on, never mantled, as fast as without.
    for (int k = 0; k < 20; ++k) {
        const double top = 0.2 * (k + 1);
        physics.add(box({1.0 + 0.2 * k + 0.1 + 2.0, top * 0.5, 20.0}, {2.1f, static_cast<float>(top * 0.5), 1.0f}));
    }
    const auto up_stairs = [&](bool climb) {
        CharacterDesc d;
        d.position = {0.0, 0.0, 20.0};
        const CharacterId c = physics.add_character(d);
        CharacterInput go{{4.0f, 0.0f, 0.0f}};
        go.climb = climb;
        physics.set_character_input(c, go);
        bool any = false;
        for (int i = 0; i < 60; ++i) {
            physics.step(1.0 / 60.0);
            any = any || state(physics, c).mantling;
        }
        const double x = state(physics, c).position.x;
        physics.remove_character(c);
        return std::pair{x, any};
    };
    const auto [plain, plain_mantled] = up_stairs(false);
    const auto [climbing, climb_mantled] = up_stairs(true);
    GIANT_CHECK(!plain_mantled && !climb_mantled && plain > 2.0 && std::fabs(climbing - plain) < 0.3);
}

GIANT_TEST("character: walking straight up a slope that also leans sideways goes straight up it, not off along it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A wide 25 degree slab rising along +x, rolled 12 degrees so it also falls away along -z (her instep,
    // seen walking up from her toes); the walk starts a little past its middle.
    BodyDesc d = box({}, {20.0f, 0.5f, 20.0f}, Motion::fixed);
    d.rotation = normalize(quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -12.0f * std::numbers::pi_v<float> / 180.0f) *
                           quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 25.0f * std::numbers::pi_v<float> / 180.0f));
    d.position = {20.0, 0.5, 0.0};
    physics.add(d);
    CharacterDesc desc;
    desc.position = {22.0, 6.0, 0.0}; // dropped onto it
    const CharacterId walker = physics.add_character(desc);
    run(physics, 1.5);
    const CharacterState was = state(physics, walker);
    GIANT_CHECK(was.on_ground && !was.on_steep);
    physics.set_character_input(walker, {{2.0f, 0.0f, 0.0f}});
    int airborne = 0;
    for (int i = 0; i < 3 * 60; ++i) {
        physics.step(1.0 / 60.0);
        if (!state(physics, walker).on_ground) ++airborne;
    }
    const CharacterState s = state(physics, walker);
    GIANT_CHECK(airborne == 0 && s.position.x > was.position.x + 4.0 && s.position.y > was.position.y + 1.5);
    GIANT_CHECK(std::fabs(s.position.z - was.position.z) < 0.1); // (it slid off along the slope half a metre before)
}

GIANT_TEST("character: walking up a slope it stays on the ground over the crest and on bumpy ground; jumps as high downhill") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A 30 degree ramp up to a flat top 3 m up, along +x.
    const double a = 30.0 * std::numbers::pi / 180.0;
    BodyDesc ramp = box({}, {3.0f, 0.25f, 4.0f}, Motion::fixed);
    const float h = static_cast<float>(a * 0.5);
    ramp.rotation = {0.0f, 0.0f, std::sin(h), std::cos(h)};
    ramp.position = {3.0 * std::cos(a) - 0.25 * std::sin(a), 3.0 * std::sin(a) - 0.25 * std::cos(a), 0.0};
    physics.add(ramp);
    physics.add(box({6.0 * std::cos(a) + 3.9, 6.0 * std::sin(a) - 0.25, 0.0}, {4.0f, 0.25f, 4.0f}, Motion::fixed));
    CharacterDesc desc;
    desc.position = {-2.0, 0.0, 0.0};
    const CharacterId walker = physics.add_character(desc);
    run(physics, 0.5);
    for (const float speed : {2.0f, 6.0f}) {
        physics.set_character_input(walker, {});
        physics.set_character_position(walker, {-2.0, 0.0, 0.0});
        run(physics, 0.5);
        physics.set_character_input(walker, {{speed, 0.0f, 0.0f}});
        int airborne = 0;
        for (int i = 0; i < 60 * 10 / static_cast<int>(speed); ++i) {
            physics.step(1.0 / 60.0);
            if (!state(physics, walker).on_ground) ++airborne;
        }
        const CharacterState s = state(physics, walker);
        GIANT_CHECK(s.position.x > 6.0 * std::cos(a) + 1.0 && s.on_ground);
        GIANT_CHECK(airborne <= 1);
    }
    // A jump walking down it rises as on the flat: the slope's way down is not taken off it.
    const auto rise = [&](const DVec3& from, const Vec3& walk) {
        physics.set_character_input(walker, {});
        physics.set_character_position(walker, from);
        run(physics, 0.5);
        physics.set_character_input(walker, {walk});
        run(physics, 0.3);
        const double y0 = state(physics, walker).position.y;
        physics.jump(walker, 5.0f);
        double top = y0;
        for (int i = 0; i < 30; ++i) {
            physics.step(1.0 / 60.0);
            top = std::max(top, state(physics, walker).position.y);
        }
        return top - y0;
    };
    const double flat = rise({-6.0, 0.0, 0.0}, {-4.0f, 0.0f, 0.0f});
    const double down = rise({5.0 * std::cos(a), 5.0 * std::sin(a) + 0.1, 0.0}, {-4.0f, 0.0f, 0.0f});
    GIANT_CHECK(flat > 1.0 && down > 0.8 * flat);
    // Bumpy ground (1 m samples, hills and a hand's bumps), run across fast: on it throughout.
    BodyDesc bumpy;
    bumpy.position = {0.0, 0.0, 200.0};
    HeightShape hf;
    hf.samples = 65;
    hf.spacing = 1.0f;
    for (u32 j = 0; j < hf.samples; ++j) {
        for (u32 i = 0; i < hf.samples; ++i) {
            hf.heights.push_back(1.0f * std::sin(static_cast<float>(i) * 0.2f) * std::cos(static_cast<float>(j) * 0.15f) +
                                 0.05f * std::sin(static_cast<float>(i) * 2.1f + static_cast<float>(j) * 1.3f));
        }
    }
    bumpy.parts.push_back({hf});
    physics.add(bumpy);
    physics.set_character_input(walker, {});
    physics.set_character_position(walker, {4.0, 3.0, 232.0});
    run(physics, 1.0);
    physics.set_character_input(walker, {{8.0f, 0.0f, 0.0f}});
    int airborne = 0;
    for (int i = 0; i < 6 * 60; ++i) {
        physics.step(1.0 / 60.0);
        if (!state(physics, walker).on_ground) ++airborne;
    }
    GIANT_CHECK(airborne < 5); // (a vertical lift onto the slope instead left it in the air 75 steps here)
}

GIANT_TEST("character: climbs a giant's leg that leans out over it, shin, knee and thigh, to its top") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A leg at about 30 times a person's size, its lower part leaning out toward the climber (who
    // comes from +z): a shin 1.3 m thick at the ankle 2 m up, out 1.9 m by the knee 14 m up, then a
    // thicker thigh leaning back in to the hip 26 m up. Capsules, as a giant's limbs are.
    const auto limb = [&](DVec3 a, DVec3 b, float radius) {
        const DVec3 d{b.x - a.x, b.y - a.y, b.z - a.z};
        const double len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const Vec3 way{static_cast<float>(d.x / len), static_cast<float>(d.y / len), static_cast<float>(d.z / len)};
        BodyDesc body;
        body.parts.push_back({CapsuleShape{static_cast<float>(0.5 * len), radius}, {}, {}});
        body.position = {0.5 * (a.x + b.x), 0.5 * (a.y + b.y), 0.5 * (a.z + b.z)};
        // (Y turned onto `way`.)
        const Vec3 y{0.0f, 1.0f, 0.0f};
        Vec3 axis{y.y * way.z - y.z * way.y, y.z * way.x - y.x * way.z, y.x * way.y - y.y * way.x};
        const float s = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
        const float c = way.y;
        if (s > 1e-6f) {
            axis = {axis.x / s, axis.y / s, axis.z / s};
            const float half = 0.5f * std::atan2(s, c);
            body.rotation = Quat{axis.x * std::sin(half), axis.y * std::sin(half), axis.z * std::sin(half), std::cos(half)};
        }
        return physics.add(body);
    };
    physics.add(box({0.0, 1.0, 0.8}, {1.2f, 1.0f, 2.6f})); // foot: 2 m high, toes out to z 3.4
    limb({0.0, 2.0, 0.0}, {0.0, 14.0, 1.9}, 1.3f);  // shin
    limb({0.0, 14.0, 1.9}, {0.0, 26.0, 0.5}, 2.0f); // thigh
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 7.0};
    const CharacterId climber = physics.add_character(desc);
    run(physics, 0.3);
    CharacterInput in;
    in.velocity = {0.0f, 0.0f, -2.0f};
    in.climb = true;
    physics.set_character_input(climber, in);
    double top = 0.0;
    for (int i = 0; i < 60 * 60; ++i) {
        physics.step(1.0 / 60.0);
        top = std::max(top, state(physics, climber).position.y);
    }
    GIANT_CHECK(top > 25.0);
}

GIANT_TEST("character: climbs a giant's back, out along the underside of her buttock and up a face leaning back, to the top") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // Her back at about 30 times a person's size, the climber coming from +z: a wall 24 m high (face
    // at z 0), a buttock bulging 3 m out of it between 7 m and 17 m up (a ball: its underside slopes
    // out and up over the climber's head, its top eases back to near flat), and over the wall a face
    // leaning back up to 32 m (too steep to stand on, 55 degrees, met only by the climber's feet).
    physics.add(box({0.0, 12.0, -3.0}, {6.0f, 12.0f, 3.0f}));
    BodyDesc bulge;
    bulge.parts.push_back({SphereShape{5.0f}, {}, {}});
    bulge.position = {0.0, 12.0, -2.0};
    physics.add(bulge);
    BodyDesc lean;
    lean.parts.push_back({BoxShape{{6.0f, 5.0f, 3.0f}}, {}, {}});
    lean.position = {0.0, 26.37, -5.33}; // (its face's lower edge on the wall's top edge, 24 m up)
    const float tilt = 0.5f * (90.0f - 55.0f) * std::numbers::pi_v<float> / 180.0f; // (about x: its face leans back)
    lean.rotation = Quat{-std::sin(tilt), 0.0f, 0.0f, std::cos(tilt)};
    physics.add(lean);
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 6.0};
    const CharacterId climber = physics.add_character(desc);
    run(physics, 0.3);
    CharacterInput in;
    in.velocity = {0.0f, 0.0f, -2.0f};
    in.climb = true;
    physics.set_character_input(climber, in);
    double top = 0.0;
    double drop = 0.0; // (the most it fell back on the way up)
    for (int i = 0; i < 60 * 60; ++i) {
        physics.step(1.0 / 60.0);
        const double y = state(physics, climber).position.y;
        if (top < 31.0) drop = std::max(drop, top - y);
        top = std::max(top, y);
    }
    GIANT_CHECK(top > 31.0);
    GIANT_CHECK(drop < 1.0); // (never let go on the way)
}

GIANT_TEST("character: walks in under a lifted heel, takes hold of its underside and climbs out and up its back without letting go") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A heel lifted off the ground: a box tipped about x so its underside slopes down away from the
    // climber (its lower back edge 2.3 m up at z 0), nothing at chest height to hold.
    BodyDesc heel = box({0.0, 2.3, -4.472}, {3.0f, 2.0f, 4.0f});
    const float tilt = -0.5f * 26.57f * std::numbers::pi_v<float> / 180.0f;
    heel.rotation = Quat{std::sin(tilt), 0.0f, 0.0f, std::cos(tilt)};
    physics.add(heel);
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 3.0};
    const CharacterId climber = physics.add_character(desc);
    run(physics, 0.3);
    CharacterInput in;
    in.velocity = {0.0f, 0.0f, -2.0f};
    in.climb = true;
    physics.set_character_input(climber, in);
    bool took = false;
    double top = 0.0;
    double drop = 0.0; // (the most it fell back on the way up)
    for (int i = 0; i < 60 * 12; ++i) {
        physics.step(1.0 / 60.0);
        const CharacterState s = state(physics, climber);
        took = took || s.climbing;
        if (took && top < 5.5) drop = std::max(drop, top - s.position.y);
        top = std::max(top, s.position.y);
    }
    GIANT_CHECK(took);
    GIANT_CHECK(top > 5.5); // (onto its top)
    GIANT_CHECK(drop < 0.1); // (never let go on the way: coming out from under, it reaches for the heel's back)
}

GIANT_TEST("character: climbing a wall under a flat overhang it works out along its underside and up its edge onto it, not let go there") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    physics.add(box({0.0, 5.0, -2.0}, {4.0f, 5.0f, 2.0f})); // a wall, its face at z 0, 10 m high
    physics.add(box({0.0, 4.25, 1.0}, {4.0f, 0.25f, 1.0f})); // a slab 2 m out from it, its underside 4 m up, 0.5 m thick
    CharacterDesc desc;
    desc.position = {0.0, 0.0, 1.0};
    const CharacterId climber = physics.add_character(desc);
    run(physics, 0.3);
    CharacterInput in;
    in.velocity = {0.0f, 0.0f, -2.0f};
    in.climb = true;
    physics.set_character_input(climber, in);
    bool took = false;
    double top = 0.0;
    double drop = 0.0;
    for (int i = 0; i < 60 * 10; ++i) {
        physics.step(1.0 / 60.0);
        const CharacterState s = state(physics, climber);
        took = took || s.climbing;
        if (took && top < 4.5) drop = std::max(drop, top - s.position.y);
        top = std::max(top, s.position.y);
    }
    GIANT_CHECK(took);
    GIANT_CHECK(top > 4.4);   // (onto the slab, 4.5 m up)
    GIANT_CHECK(drop < 0.1); // (never let go under it or at its edge)
}

GIANT_TEST("character: what is a part of it does not hold it; it holds everyone else, and nobody once it is nobody's") {
    JobSystem jobs(2);
    PhysicsWorld world(jobs);
    world.add(ground());
    // A limb across the way of both, moving with neither.
    const BodyDesc limb = box({1.0, 1.5, 0.0}, {0.5f, 1.5f, 4.0f}, Motion::kinematic);
    const BodyId body = world.add(limb);
    world.set_part_of(body, 7);
    CharacterDesc own;
    own.position = {-1.0, 0.0, -2.0};
    own.user = 7;
    CharacterDesc other = own;
    other.position = {-1.0, 0.0, 2.0};
    other.user = 8;
    const CharacterId a = world.add_character(own), b = world.add_character(other);
    CharacterInput go;
    go.velocity = {2.0f, 0.0f, 0.0f};
    world.set_character_input(a, go);
    world.set_character_input(b, go);
    for (int i = 0; i < 120; ++i) world.step(PhysicsWorld::k_step_seconds);
    GIANT_CHECK(world.character_state(a)->position.x > 2.5);
    GIANT_CHECK(world.character_state(b)->position.x < 0.3);
    // Its own again no longer: held on the way back.
    world.set_part_of(body, 0);
    go.velocity = {-2.0f, 0.0f, 0.0f};
    world.set_character_input(a, go);
    for (int i = 0; i < 180; ++i) world.step(PhysicsWorld::k_step_seconds);
    GIANT_CHECK(world.character_state(a)->position.x > 1.6);
    // Removed: forgotten with it.
    world.set_part_of(body, 7);
    world.remove(body);
    for (int i = 0; i < 120; ++i) world.step(PhysicsWorld::k_step_seconds);
    GIANT_CHECK(world.character_state(a)->position.x < 0.0);
}

GIANT_TEST("character: run into a wall it bumps it once, by its mass and speed; a walk, a graze, standing on and pushing on do not") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    const BodyId wall = physics.add(box({10.5, 1.0, 0.0}, {0.5f, 1.0f, 50.0f}));
    const auto bumps = [&](float vx, float vz, float mass, double seconds) {
        CharacterDesc desc;
        desc.position = {6.0, 0.0, 0.0};
        desc.mass = mass;
        desc.user = 77;
        const CharacterId c = physics.add_character(desc);
        CharacterInput in{{vx, 0.0f, vz}};
        physics.set_character_input(c, in);
        std::vector<ContactHit> out;
        for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i) {
            physics.step(1.0 / 60.0);
            for (const ContactHit& h : physics.hits()) {
                if (h.bump) out.push_back(h);
            }
        }
        physics.remove_character(c);
        return out;
    };
    // At 8 m/s, then pressed on for seconds: one blow, a quarter of its mass times its speed.
    std::vector<ContactHit> hit = bumps(8.0f, 0.0f, 80.0f, 3.0);
    GIANT_CHECK(hit.size() == 1);
    if (!hit.empty()) {
        GIANT_CHECK(hit[0].striker && !hit[0].pressed && hit[0].a == k_no_body && hit[0].b == wall && hit[0].user == 77);
        GIANT_CHECK(std::fabs(hit[0].impulse - 160.0f) < 10.0f && hit[0].normal.x > 0.95f && std::fabs(hit[0].point.x - 10.0) < 0.1);
    }
    GIANT_CHECK(bumps(1.4f, 0.0f, 80.0f, 4.0).empty()); // a walk
    GIANT_CHECK(bumps(1.0f, 8.0f, 80.0f, 5.0).empty()); // along it, at a slant
    // Somebody twice as tall, walking: as heavy a blow as a person's run.
    hit = bumps(2.0f, 0.0f, 640.0f, 4.0);
    GIANT_CHECK(hit.size() == 1 && hit[0].impulse > 300.0f);
    // A heavy one leaning on a wall whose body is made anew (a piece of it broke): not run into again.
    {
        CharacterDesc big;
        big.position = {6.0, 0.0, 0.0};
        big.mass = 5120.0f;
        big.user = 78;
        const CharacterId c = physics.add_character(big);
        physics.set_character_input(c, CharacterInput{{3.0f, 0.0f, 0.0f}});
        usize struck = 0;
        BodyId mine = wall;
        for (int i = 0; i < 360; ++i) {
            if (i > 180 && i % 10 == 0) {
                physics.remove(mine);
                mine = physics.add(box({10.5, 1.0, 0.0}, {0.5f, 1.0f, 50.0f}));
            }
            physics.step(1.0 / 60.0);
            for (const ContactHit& h : physics.hits()) struck += h.bump ? 1u : 0u;
        }
        GIANT_CHECK(struck == 1);
        physics.remove_character(c);
        // One with limbs of its own strikes with those.
        BodyDesc limb = box({-50.0, 1.0, 0.0}, {0.1f, 0.1f, 0.1f});
        limb.motion = Motion::kinematic;
        const BodyId arm = physics.add(limb);
        physics.set_part_of(arm, 77);
        GIANT_CHECK(bumps(8.0f, 0.0f, 80.0f, 2.0).empty());
        physics.remove(arm);
        GIANT_CHECK(bumps(8.0f, 0.0f, 80.0f, 2.0).size() == 1);
    }
    // A jump's landing is none; a long fall's is.
    CharacterDesc desc;
    desc.position = {0.0, 1.2, 0.0};
    CharacterId c = physics.add_character(desc);
    usize landed = 0;
    const auto fall = [&] {
        for (int i = 0; i < 240; ++i) {
            physics.step(1.0 / 60.0);
            for (const ContactHit& h : physics.hits()) landed += h.bump ? 1u : 0u;
        }
    };
    fall();
    GIANT_CHECK(landed == 0);
    physics.remove_character(c);
    desc.position = {0.0, 12.0, 0.0};
    c = physics.add_character(desc);
    fall();
    GIANT_CHECK(landed == 1);
}

GIANT_TEST("character: a piece made again taller under what stands on it lifts them onto its top, not what is under an arch") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    // A low block with a crate and a player on it; an arch (a slab on nothing) with a crate under it; a block of
    // boxes (a convex part) with a crate on it.
    BodyId low = physics.add(mesh_box({0.0, 0.5, 0.0}, {2.0f, 0.5f, 2.0f}));
    const BodyId crate = physics.add(box({0.6, 1.25, 0.4}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    CharacterDesc desc;
    desc.position = {-1.0, 1.0, -1.0};
    const CharacterId player = physics.add_character(desc);
    BodyId arch = physics.add(mesh_box({10.0, 2.5, 0.0}, {2.0f, 0.2f, 2.0f}));
    const BodyId under = physics.add(box({10.2, 0.25, 0.1}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    BodyId solid = physics.add(box({20.0, 0.5, 0.0}, {2.0f, 0.5f, 2.0f}));
    const BodyId on_solid = physics.add(box({20.3, 1.25, 0.2}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    run(physics, 1.0);
    GIANT_CHECK(std::fabs(physics.state(crate)->position.y - 1.25) < 0.02 && std::fabs(state(physics, player).position.y - 1.0) < 0.02);
    // Nothing in it yet: nothing lifted.
    GIANT_CHECK(physics.lift_out_of(low) == 0 && physics.lift_out_of(arch) == 0);
    // Made again 2 m taller (past the crate's top: it is wholly in it), and the arch thicker (still clear of the crate).
    const auto swap = [&](BodyId& was, const BodyDesc& now) {
        const BodyId made = physics.add(now);
        const usize lifted = physics.lift_out_of(made);
        physics.remove(was);
        was = made;
        return lifted;
    };
    GIANT_CHECK(swap(low, mesh_box({0.0, 1.5, 0.0}, {2.0f, 1.5f, 2.0f})) == 2);
    GIANT_CHECK(swap(arch, mesh_box({10.0, 2.5, 0.0}, {2.0f, 0.4f, 2.0f})) == 0);
    GIANT_CHECK(swap(solid, box({20.0, 1.0, 0.0}, {2.0f, 1.0f, 2.0f})) == 1);
    run(physics, 1.5);
    GIANT_CHECK(std::fabs(physics.state(crate)->position.y - 3.25) < 0.03);
    const CharacterState p = state(physics, player);
    GIANT_CHECK(std::fabs(p.position.y - 3.0) < 0.03 && p.on_ground);
    GIANT_CHECK(std::fabs(physics.state(under)->position.y - 0.25) < 0.02);
    GIANT_CHECK(std::fabs(physics.state(on_solid)->position.y - 2.25) < 0.03);
    // A room in a piece (a floor under a roof): what stands on the floor when it rises goes onto the floor, not the roof.
    BodyDesc room = mesh_box({30.0, 0.25, 0.0}, {2.0f, 0.25f, 2.0f});
    BodyDesc roof = mesh_box({30.0, 3.0, 0.0}, {2.0f, 0.2f, 2.0f});
    BodyDesc both;
    both.parts = {room.parts[0], roof.parts[0]};
    both.parts[0].offset = {0.0f, 0.25f, 0.0f};
    both.parts[1].offset = {0.0f, 3.0f, 0.0f};
    both.position = {30.0, 0.0, 0.0};
    BodyId house = physics.add(both);
    const BodyId guest = physics.add(box({30.2, 0.75, 0.3}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    run(physics, 1.0);
    BodyDesc higher = both;
    higher.parts[0] = mesh_box({0.0, 0.0, 0.0}, {2.0f, 0.5f, 2.0f}).parts[0];
    higher.parts[0].offset = {0.0f, 0.5f, 0.0f};
    GIANT_CHECK(swap(house, higher) == 1);
    run(physics, 1.0);
    GIANT_CHECK(std::fabs(physics.state(guest)->position.y - 1.25) < 0.03);
}

GIANT_TEST("character: a piece made again lifts only what is in it: not what leans on a turned wall or lies on a ramp; heaps stay heaps") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground());
    const auto swap = [&](BodyId& was, const BodyDesc& now) {
        const BodyId made = physics.add(now);
        const usize lifted = physics.lift_out_of(made);
        physics.remove(was);
        was = made;
        return lifted;
    };
    // A 4 m wall turned 22.5 degrees, a player and a ball against it.
    BodyDesc wall = mesh_box({0.0, 2.0, 0.0}, {0.2f, 2.0f, 3.0f});
    wall.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.3927f);
    BodyId w = physics.add(wall);
    CharacterDesc desc;
    desc.position = {-0.55, 0.0, 0.0};
    const CharacterId player = physics.add_character(desc);
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.position = {0.5, 0.3, 0.6};
    ball.parts.push_back({SphereShape{0.3f}});
    const BodyId b = physics.add(ball);
    // A 20 degree ramp with a crate and a player on it.
    BodyDesc ramp = mesh_box({20.0, 0.0, 0.0}, {3.0f, 0.5f, 2.0f});
    ramp.rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.349f);
    BodyId r = physics.add(ramp);
    const BodyId on_ramp = physics.add(box({20.0, 1.0, 0.8}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    CharacterDesc on;
    on.position = {20.0, 0.8, -0.8};
    const CharacterId climber = physics.add_character(on);
    run(physics, 1.5);
    const double ball_y = physics.state(b)->position.y, crate_y = physics.state(on_ramp)->position.y;
    const double player_y = state(physics, player).position.y, climber_y = state(physics, climber).position.y;
    GIANT_CHECK(player_y < 0.1 && ball_y < 0.4);
    GIANT_CHECK(swap(w, wall) == 0 && swap(r, ramp) == 0);
    run(physics, 0.5);
    GIANT_CHECK(std::fabs(physics.state(b)->position.y - ball_y) < 0.05 && std::fabs(state(physics, player).position.y - player_y) < 0.05);
    GIANT_CHECK(std::fabs(physics.state(on_ramp)->position.y - crate_y) < 0.1 && std::fabs(state(physics, climber).position.y - climber_y) < 0.1);
    // A room of solid parts (a kit's hulls): a floor thickened under a crate puts it on the floor, not the roof.
    BodyDesc house;
    house.position = {40.0, 0.0, 0.0};
    house.parts.push_back({BoxShape{{2.0f, 0.25f, 2.0f}}, {0.0f, 0.25f, 0.0f}});
    house.parts.push_back({BoxShape{{2.0f, 0.2f, 2.0f}}, {0.0f, 3.0f, 0.0f}});
    BodyId h = physics.add(house);
    const BodyId guest = physics.add(box({40.2, 0.75, 0.3}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    // A heap of two crates on a low block, and a crate on top of the heap.
    BodyId low = physics.add(mesh_box({60.0, 0.25, 0.0}, {2.0f, 0.25f, 2.0f}));
    const BodyId first = physics.add(box({60.0, 0.75, 0.0}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    const BodyId second = physics.add(box({60.0, 1.25, 0.0}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    const BodyId third = physics.add(box({60.0, 1.75, 0.0}, {0.25f, 0.25f, 0.25f}, Motion::dynamic));
    run(physics, 1.0);
    BodyDesc thicker = house;
    thicker.parts[0] = {BoxShape{{2.0f, 0.5f, 2.0f}}, {0.0f, 0.5f, 0.0f}};
    GIANT_CHECK(swap(h, thicker) == 1);
    // Up 1.2 m: the first crate wholly in it, the second's middle in it, the third on them.
    GIANT_CHECK(swap(low, mesh_box({60.0, 0.85, 0.0}, {2.0f, 0.85f, 2.0f})) == 3);
    run(physics, 1.0);
    GIANT_CHECK(std::fabs(physics.state(guest)->position.y - 1.25) < 0.03);
    const DVec3 p1 = physics.state(first)->position, p2 = physics.state(second)->position, p3 = physics.state(third)->position;
    GIANT_CHECK(std::fabs(p1.y - 1.95) < 0.04 && std::fabs(p2.y - 2.45) < 0.04 && std::fabs(p3.y - 2.95) < 0.04);
    GIANT_CHECK(std::fabs(p1.x - 60.0) < 0.05 && std::fabs(p2.x - 60.0) < 0.05 && std::fabs(p3.x - 60.0) < 0.05);
}
