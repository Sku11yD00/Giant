// Icicles under what overhangs (icicles.h): where they hang, when they grow, what they cost, and how
// they go with what they hung from.
#include "../src/editor_commands.h"
#include "../src/icicles.h"
#include "../src/mesh_library.h"
#include "../src/scene_render.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/core/jobs.h"
#include "giant/rhi/rhi.h"
#include "giant/sim/physics.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// A block, its top sloping by `slope` along x from its middle.
struct Block {
    DVec3 middle{}, half{};
    double slope = 0.0;
};

struct Yard {
    std::vector<Block> blocks;
    double ground = 0.0;
    u32 rays = 0;
    std::optional<double> down(double x, double z, double from, double distance) {
        ++rays;
        double best = ground <= from ? ground : -1e30;
        for (const Block& b : blocks) {
            if (std::abs(x - b.middle.x) > b.half.x || std::abs(z - b.middle.z) > b.half.z) continue;
            const double top = b.middle.y + b.half.y + b.slope * (x - b.middle.x);
            if (top <= from) best = std::max(best, top);
        }
        return best >= from - distance ? std::optional<double>(best) : std::nullopt;
    }
    std::optional<double> up(const DVec3& p, double distance) {
        ++rays;
        std::optional<double> best;
        if (p.y < ground && ground <= p.y + distance) best = ground; // (from under it, the ground is met too)
        for (const Block& b : blocks) {
            if (std::abs(p.x - b.middle.x) > b.half.x || std::abs(p.z - b.middle.z) > b.half.z) continue;
            const double rise = b.slope * (p.x - b.middle.x), low = b.middle.y - b.half.y + rise, high = b.middle.y + b.half.y + rise;
            if (p.y > high || low > p.y + distance) continue;
            const double at = std::max(low, p.y); // (begun inside: there, as the physics answers)
            if (!best || at < *best) best = at;
        }
        return best;
    }
};

world::Weather cold_weather(float temperature = -8.0f) {
    world::Weather w;
    w.temperature = temperature;
    return w;
}

world::Ground snowed(float cover = 1.0f) {
    world::Ground g;
    g.snow_cover = cover;
    return g;
}

void run(Icicles& icicles, Yard& yard, const DVec3& camera, int frames, float amount = 1.0f,
         const std::optional<world::Weather>& weather = cold_weather(), const world::Ground& ground = snowed(), double seconds = 1.0 / 60.0, u64 bodies = 0) {
    for (int i = 0; i < frames; ++i) {
        icicles.update(
            amount, weather, ground, camera, seconds, [&](double x, double z, double from, double d) { return yard.down(x, z, from, d); },
            [&](const DVec3& p, double d) { return yard.up(p, d); }, bodies);
    }
}

std::vector<Icicles::Icicle> sorted(const Icicles& icicles) {
    std::vector<Icicles::Icicle> all = icicles.all();
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
        return std::tie(a.at.x, a.at.z, a.at.y) < std::tie(b.at.x, b.at.z, b.at.y);
    });
    return all;
}

} // namespace

GIANT_TEST("icicles: they hang from the underside of what overhangs, along its edges, none from a wall or a crate on the ground") {
    for (const DVec3 origin : {DVec3{}, DVec3{-30'013.3, 200.0, 12'007.7}}) {
        Yard yard;
        yard.ground = origin.y;
        yard.blocks = {{origin + DVec3{1.13, 3.0, 0.41}, {3.0, 0.1, 2.0}}};
        Icicles icicles;
        run(icicles, yard, origin + DVec3{0.0, 1.7, 9.0}, 900);
        const auto all = sorted(icicles);
        u32 sides[4] = {};
        for (const Icicles::Icicle& i : all) {
            const double x = i.at.x - origin.x - 1.13, z = i.at.z - origin.z - 0.41;
            GIANT_CHECK(std::abs(i.at.y - (origin.y + 2.904)) < 1e-6);
            GIANT_CHECK(std::abs(x) <= 3.0 && std::abs(z) <= 2.0);
            const double from_x = 3.0 - std::abs(x), from_z = 2.0 - std::abs(z);
            // (At a corner of the slab the two crossings' line cuts it off.)
            GIANT_CHECK(std::min(from_x, from_z) < 0.06 || (from_x < 0.55 && from_z < 0.55));
            if (std::min(from_x, from_z) < 0.06) ++sides[from_x < from_z ? (x > 0.0 ? 0 : 1) : (z > 0.0 ? 2 : 3)];
            GIANT_CHECK(i.length >= 0.02f && i.length < 1.2f && i.width > 0.005f && i.width < 0.08f && i.shape < Icicles::k_shapes);
        }
        std::printf("    a slab of 20 m of edge: %zu icicles, %u %u %u %u a side\n", all.size(), sides[0], sides[1], sides[2], sides[3]);
        GIANT_CHECK(all.size() > 50 && all.size() < 230);
        for (const u32 s : sides) GIANT_CHECK(s >= 5);
        // Nothing overhangs: a crate, a wall, a tall block, the edge of the ground.
        yard.blocks = {{origin + DVec3{0.0, 0.5, 0.0}, {0.5, 0.5, 0.5}}, {origin + DVec3{4.0, 3.0, 0.0}, {2.0, 3.0, 0.15}}, {origin + DVec3{-6.0, 5.0, 0.0}, {2.0, 5.0, 2.0}}};
        Icicles none;
        run(none, yard, origin + DVec3{0.0, 1.7, 9.0}, 900);
        GIANT_CHECK(none.all().empty() && !none.stats().waiting && none.stats().tiles > 150);
        // A shelf a hand over the ground has no air under it.
        yard.blocks = {{origin + DVec3{0.0, 0.7, 0.0}, {2.0, 0.4, 2.0}}};
        Icicles low;
        run(low, yard, origin + DVec3{0.0, 1.7, 9.0}, 900);
        GIANT_CHECK(low.all().empty());
        // A deck lower than an underside is looked for from: its own underside, not the ground.
        yard.blocks = {{origin + DVec3{0.0, 1.1, 0.0}, {3.0, 0.1, 2.0}}};
        Icicles deck;
        run(deck, yard, origin + DVec3{0.0, 1.7, 9.0}, 900);
        GIANT_CHECK(deck.all().size() > 50);
        for (const Icicles::Icicle& i : deck.all()) GIANT_CHECK(std::abs(i.at.y - (origin.y + 1.004)) < 1e-6 && i.length < 0.9f);
        // A box on a flat roof: none from it, nor on the ceiling under it.
        yard.blocks = {{origin + DVec3{0.0, 3.5, 0.0}, {1.0, 0.5, 1.0}}, {origin + DVec3{0.0, 2.9, 0.0}, {6.0, 0.1, 6.0}}};
        Icicles unit;
        run(unit, yard, origin + DVec3{0.0, 1.7, 9.0}, 900);
        GIANT_CHECK(unit.all().size() > 50);
        for (const Icicles::Icicle& i : unit.all()) GIANT_CHECK(std::max(std::abs(i.at.x - origin.x), std::abs(i.at.z - origin.z)) > 5.0);
    }
}

GIANT_TEST("icicles: the physics' answers: a mesh's inside is no underside, nor is a hidden thing or a loose one") {
    JobSystem jobs(2);
    const auto box = [](const DVec3& at, const Vec3& half, u64 user = 0, sim::Motion motion = sim::Motion::fixed) {
        sim::BodyDesc d;
        d.position = at;
        d.motion = motion;
        d.user = user;
        d.parts.push_back({sim::BoxShape{half}});
        return d;
    };
    const auto mesh_box = [](const DVec3& at, const Vec3& h) {
        sim::TriangleShape t;
        for (int i = 0; i < 8; ++i) t.points.push_back({(i & 1) != 0 ? h.x : -h.x, (i & 2) != 0 ? h.y : -h.y, (i & 4) != 0 ? h.z : -h.z});
        t.corners = {0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5};
        sim::BodyDesc d;
        d.position = at;
        d.parts.push_back({t});
        return d;
    };
    const auto hung = [&](const std::vector<sim::BodyDesc>& bodies, const world::Scene& scene, u32 frames = 700) {
        sim::PhysicsWorld physics(jobs);
        for (const sim::BodyDesc& d : bodies) physics.add(d);
        physics.add(box({0.0, -0.5, 0.0}, {60.0f, 0.5f, 60.0f})); // the ground
        Icicles icicles;
        for (u32 i = 0; i < frames; ++i) {
            icicles.update(
                1.0f, cold_weather(), snowed(), {0.0, 1.7, 9.0}, 1.0 / 60.0,
                [&](double x, double z, double from, double d) { return Icicles::down_in(physics, scene, x, z, from, d); },
                [&](const DVec3& p, double d) { return Icicles::up_in(physics, scene, p, d); }, physics.stats().bodies);
        }
        return icicles.all();
    };
    world::Scene scene;
    for (const auto& all : {hung({box({0.0, 3.0, 0.0}, {3.0f, 0.1f, 2.0f})}, scene), hung({mesh_box({0.0, 3.0, 0.0}, {3.0f, 0.1f, 2.0f})}, scene)}) {
        std::printf("    a slab: %zu\n", all.size());
        GIANT_CHECK(all.size() > 50);
        for (const Icicles::Icicle& i : all) GIANT_CHECK(std::abs(i.at.y - 2.904) < 0.002);
    }
    GIANT_CHECK(hung({mesh_box({0.0, 3.0, 0.0}, {3.0f, 3.0f, 2.0f})}, scene).empty()); // a house's walls, down to the ground
    GIANT_CHECK(hung({box({0.0, 3.0, 0.0}, {3.0f, 3.0f, 2.0f})}, scene).empty());
    GIANT_CHECK(hung({box({0.0, 1.0, 0.0}, {2.0f, 1.0f, 2.0f}), box({0.0, 3.0, 0.0}, {2.0f, 1.0f, 2.0f})}, scene).empty()); // two boxes, one on the other
    GIANT_CHECK(hung({box({0.0, 0.5, 0.0}, {0.5f, 0.5f, 0.5f})}, scene).empty());
    GIANT_CHECK(hung({box({0.0, 3.0, 0.0}, {3.0f, 0.1f, 2.0f}, 0, sim::Motion::kinematic)}, scene).empty());
    world::Entity roof;
    roof.name = "roof";
    const world::EntityId id = scene.add(roof);
    GIANT_CHECK(!hung({box({0.0, 3.0, 0.0}, {3.0f, 0.1f, 2.0f}, id)}, scene).empty());
    scene.modify(id)->visible = false;
    GIANT_CHECK(hung({box({0.0, 3.0, 0.0}, {3.0f, 0.1f, 2.0f}, id)}, scene).empty());
}

GIANT_TEST("icicles: along a roof's level eaves, not up its sloping sides") {
    Yard yard;
    yard.blocks = {{{0.0, 4.0, 0.0}, {3.0, 0.1, 4.0}, 0.6}}; // falling along x: eaves at x = -3 and 3, sides at z = -4 and 4
    Icicles icicles;
    run(icicles, yard, {0.0, 1.7, 12.0}, 900);
    u32 eaves = 0;
    for (const Icicles::Icicle& i : icicles.all()) {
        GIANT_CHECK(3.0 - std::abs(i.at.x) < 0.55);
        GIANT_CHECK(std::abs(i.at.y - (3.904 + 0.6 * i.at.x)) < 0.02);
        ++eaves;
    }
    std::printf("    16 m of eaves: %u\n", eaves);
    GIANT_CHECK(eaves > 40);
}

GIANT_TEST("icicles: the same ones whichever way the camera came, and only those near it are kept") {
    Yard yard;
    yard.blocks = {{{1.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}, {{300.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}};
    Icicles one, other;
    run(one, yard, {0.0, 1.7, 9.0}, 900);
    run(other, yard, {300.0, 1.7, 9.0}, 900);
    GIANT_CHECK(!other.all().empty());
    for (int i = 0; i < 300; ++i) run(other, yard, {300.0 - i, 1.7, -5.0}, 1); // (60 m/s)
    run(other, yard, {0.0, 5.7, -9.0}, 900);
    GIANT_CHECK(sorted(one) == sorted(other) && other.stats().tiles < 260);
}

GIANT_TEST("icicles: grown by lying snow and frost, melted by warmth; no rays asked when there are none to be") {
    GIANT_CHECK(Icicles::grown(cold_weather(), snowed()) == 1.0f);
    GIANT_CHECK(Icicles::grown(cold_weather(5.0f), snowed()) == 0.0f && Icicles::grown(cold_weather(), snowed(0.0f)) == 0.0f);
    GIANT_CHECK(Icicles::grown(std::nullopt, snowed()) == 0.0f && Icicles::grown(cold_weather(NAN), snowed()) == 0.0f && Icicles::grown(cold_weather(), snowed(NAN)) == 0.0f);
    const float thaw = Icicles::grown(cold_weather(-1.0f), snowed());
    GIANT_CHECK(thaw > 0.2f && thaw < 0.8f);
    Yard yard;
    yard.blocks = {{{1.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}};
    const DVec3 camera{0.0, 1.7, 9.0};
    Icicles icicles;
    run(icicles, yard, camera, 100, 1.0f, cold_weather(8.0f));
    run(icicles, yard, camera, 100, 0.0f);
    run(icicles, yard, camera, 100, NAN);
    run(icicles, yard, {NAN, 0.0, 0.0}, 100);
    GIANT_CHECK(yard.rays == 0 && icicles.stats().tiles == 0);
    // At most so many a frame, fewer once all is known, and all of it known within ten seconds (nothing drawn: no renderer).
    int frames = 0;
    do {
        yard.rays = 0;
        run(icicles, yard, camera, 1);
        GIANT_CHECK(yard.rays <= Icicles::k_rays + 60 + Icicles::k_checks && yard.rays == icicles.stats().rays);
        ++frames;
    } while (icicles.stats().waiting && frames < 2000);
    std::printf("    all round known after %d frames\n", frames);
    GIANT_CHECK(frames < 600);
    u32 most = 0;
    for (int i = 0; i < 300; ++i) {
        yard.rays = 0;
        run(icicles, yard, camera, 1);
        most = std::max(most, yard.rays);
    }
    GIANT_CHECK(most <= Icicles::k_rays_again + 60 + Icicles::k_checks);
    GIANT_CHECK(icicles.stats().icicles > 50);
    // Paused, nothing changes; then it thaws, and all is forgotten.
    run(icicles, yard, camera, 50, 1.0f, cold_weather(8.0f), snowed(), 0.0);
    GIANT_CHECK(icicles.stats().icicles > 50);
    run(icicles, yard, camera, 200, 1.0f, cold_weather(8.0f));
    GIANT_CHECK(icicles.stats().icicles == 0 && icicles.stats().tiles == 0 && icicles.all().empty());
}

GIANT_TEST("icicles: gone within two seconds of what they hung from, and back with it") {
    Yard yard;
    yard.blocks = {{{1.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}, {{12.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}};
    const DVec3 camera{0.0, 1.7, 9.0};
    // (Only what is drawn is asked after.)
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    Icicles icicles;
    icicles.make_shapes(renderer.get());
    run(icicles, yard, camera, 900);
    const auto before = sorted(icicles);
    const Block roof = yard.blocks[0];
    yard.blocks.erase(yard.blocks.begin());
    run(icicles, yard, camera, 120);
    for (const Icicles::Icicle& i : icicles.all()) GIANT_CHECK(i.at.x > 8.0);
    GIANT_CHECK(!icicles.all().empty());
    yard.blocks.push_back(roof);
    run(icicles, yard, camera, 4000);
    GIANT_CHECK(sorted(icicles) == before);
    // A street of them (roofs every 6 m): one gone while the rest stand, told by the physics' count of bodies, and
    // one that comes in late found by it within eight seconds though its tile was looked at before.
    yard.blocks.clear();
    for (int x = -4; x <= 4; ++x) {
        for (int z = -4; z <= 4; ++z) yard.blocks.push_back({{6.0 * x, 3.0, 6.0 * z}, {2.0, 0.1, 2.0}});
    }
    run(icicles, yard, camera, 1500, 1.0f, cold_weather(), snowed(), 1.0 / 60.0, 81);
    const usize street = icicles.all().size();
    std::printf("    a street of roofs: %zu icicles in %u tiles\n", street, icicles.stats().tiles);
    const Block one = yard.blocks[40]; // the middle one
    yard.blocks.erase(yard.blocks.begin() + 40);
    run(icicles, yard, camera, 120, 1.0f, cold_weather(), snowed(), 1.0 / 60.0, 80);
    for (const Icicles::Icicle& i : icicles.all()) GIANT_CHECK(std::max(std::abs(i.at.x), std::abs(i.at.z)) > 2.1);
    yard.blocks.push_back(one);
    run(icicles, yard, camera, 1400, 1.0f, cold_weather(), snowed(), 1.0 / 60.0, 81);
    GIANT_CHECK(icicles.all().size() == street);
}

GIANT_TEST("icicles: drawn each as a mesh of its own out of the voxel world, after the far people, and gone when they melt") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    MeshLibrary meshes{renderer.get()};
    world::Scene scene;
    SceneFrame frame;
    Yard yard;
    yard.blocks = {{{1.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}};
    Icicles icicles;
    icicles.make_shapes(renderer.get());
    // Other draws (70 slots, two chunks, nothing in them) before them.
    const std::vector<FigureDraw> slots(70);
    const std::vector<u64> versions{5, 6};
    FigureDraws people;
    people.slots = slots;
    people.versions = versions;
    GIANT_CHECK(icicles.draws(&people).slots.size() == 70 && icicles.draws(nullptr).slots.empty());
    const auto draw = [&] {
        const FigureDraws& d = icicles.draws(&people);
        scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, nullptr, nullptr, {}, nullptr, nullptr, {}, nullptr, nullptr, {}, nullptr, nullptr,
                    nullptr, nullptr, nullptr, &d);
        u32 hanging = 0;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == render::k_no_mesh) continue;
            ++hanging;
            GIANT_CHECK(i.moves && i.material < frame.materials.size() && i.scale.y > 0.0f && i.scale.x > 0.0f && i.scale.x < 0.1f);
            GIANT_CHECK(frame.materials[i.material].roughness < 0.2f && frame.materials[i.material].soft_reflections && i.position.y > 2.9 && i.position.y < 2.91);
        }
        return hanging;
    };
    GIANT_CHECK(draw() == 0);
    run(icicles, yard, {0.0, 1.7, 9.0}, 900);
    GIANT_CHECK(draw() == icicles.all().size() && !icicles.all().empty());
    // What was found as the scene began has long hung there: shown grown at once. Walked up to, it grows in.
    Icicles sudden;
    sudden.make_shapes(renderer.get());
    int first = 0;
    while (sudden.all().empty() && ++first < 900) run(sudden, yard, {0.0, 1.7, 9.0}, 1);
    const FigureDraws& at_once = sudden.draws(nullptr);
    float tallest = 0.0f;
    for (const FigureDraw& f : at_once.slots) tallest = std::max(tallest, f.meshes != nullptr ? f.at.scale.y : 0.0f);
    float longest = 0.0f;
    for (const Icicles::Icicle& i : sudden.all()) longest = std::max(longest, i.length);
    GIANT_CHECK(tallest > 0.0f && tallest > 0.9f * longest);
    const u32 rebuilt = frame.cells_rebuilt;
    run(icicles, yard, {0.0, 1.7, 9.0}, 60);
    GIANT_CHECK(draw() == icicles.all().size() && frame.cells_rebuilt == 0 && rebuilt > 0); // (nothing changed: nothing sent)
    run(icicles, yard, {0.0, 1.7, 9.0}, 300, 0.1f); // (the small ones gone first)
    const u32 some = draw();
    GIANT_CHECK(some > 0 && some < icicles.all().size());
    run(icicles, yard, {0.0, 1.7, 9.0}, 300, 0.0f);
    GIANT_CHECK(draw() == 0);
    run(icicles, yard, {0.0, 1.7, 9.0}, 900);
    GIANT_CHECK(draw() == icicles.all().size() && draw() > 50);
    icicles.clear();
    GIANT_CHECK(draw() == 0);
}

GIANT_TEST("icicles: their shapes face outward, a metre long and at most a little over one round") {
    for (u32 k = 0; k < Icicles::k_shapes; ++k) {
        const geometry::TriangleMesh m = Icicles::shape(k);
        GIANT_CHECK(m.indices.size() % 3 == 0 && m.indices.size() > 200);
        float low = 0.0f, wide = 0.0f;
        for (const geometry::Vertex& v : m.vertices) {
            low = std::min(low, v.position.y);
            wide = std::max(wide, std::sqrt(v.position.x * v.position.x + v.position.z * v.position.z));
            GIANT_CHECK(v.position.y <= 0.0f && std::abs(length(v.normal) - 1.0f) < 1e-3f);
        }
        GIANT_CHECK(low == -1.0f && wide > 0.8f && wide < 1.5f);
        for (usize t = 0; t + 2 < m.indices.size(); t += 3) {
            const geometry::Vertex &a = m.vertices[m.indices[t]], &b = m.vertices[m.indices[t + 1]], &c = m.vertices[m.indices[t + 2]];
            GIANT_CHECK(dot(cross(b.position - a.position, c.position - a.position), a.normal + b.normal + c.normal) > 0.0f);
        }
    }
}

GIANT_TEST("icicles stress: random blocks, cameras, weather and broken numbers: nothing hangs in the air, all within bounds") {
    std::mt19937 rng(29);
    const auto pick = [&](double low, double high) { return low + (high - low) * static_cast<double>(rng() % 10001) / 10000.0; };
    Yard yard;
    Icicles icicles;
    DVec3 camera{0.0, 2.0, 0.0};
    for (int round = 0; round < 60; ++round) {
        yard.blocks.clear();
        for (int b = 0; b < 25; ++b) {
            yard.blocks.push_back({{pick(-30.0, 30.0), pick(0.0, 12.0), pick(-30.0, 30.0)}, {pick(0.02, 6.0), pick(0.01, 2.0), pick(0.02, 6.0)}, b % 5 == 0 ? pick(-2.0, 2.0) : 0.0});
        }
        camera = {pick(-30.0, 30.0), pick(0.0, 30.0), pick(-30.0, 30.0)};
        auto weather = std::optional<world::Weather>(cold_weather(static_cast<float>(pick(-20.0, 6.0))));
        if (rng() % 9 == 0) weather.reset();
        const double seconds = rng() % 7 == 0 ? std::numeric_limits<double>::infinity() : pick(-0.1, 0.5);
        run(icicles, yard, camera, 60, static_cast<float>(pick(-0.5, 1.5)), weather, snowed(static_cast<float>(pick(0.0, 1.2))), seconds);
        icicles.clear();
        run(icicles, yard, camera, 400);
        for (const Icicles::Icicle& i : icicles.all()) {
            GIANT_CHECK(yard.up({i.at.x, i.at.y - 0.05, i.at.z}, 0.1).has_value());
            const std::optional<double> under = yard.up({i.at.x, i.at.y - 0.05 - static_cast<double>(i.length), i.at.z}, 0.04);
            GIANT_CHECK(!under); // (its tip is in open air)
        }
    }
}

GIANT_TEST("icicles: set by command, with undo, told by get_weather") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    WeatherState weather;
    Icicles icicles;
    EditorState state;
    state.meshes = &meshes;
    state.weather = &weather;
    register_scene_commands(commands, state);
    register_weather_commands(commands, state);
    const auto call = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    GIANT_CHECK(call("get_weather").value["icicles"]["amount"] == 1.0f && call("get_weather").value["icicles"]["hanging"] == 0);
    state.icicles = &icicles;
    Yard yard;
    yard.blocks = {{{1.0, 3.0, 0.4}, {3.0, 0.1, 2.0}}};
    run(icicles, yard, {0.0, 1.7, 9.0}, 900);
    GIANT_CHECK(call("get_weather").value["icicles"]["hanging"] == icicles.all().size());
    GIANT_CHECK(call("set_icicles", {{"amount", 0.25}}).ok && state.scene.icicles == 0.25f);
    GIANT_CHECK(call("undo").ok && state.scene.icicles == 1.0f && call("redo").ok && state.scene.icicles == 0.25f);
    GIANT_CHECK(!call("set_icicles").ok && !call("set_icicles", {{"amount", 1.5}}).ok && !call("set_icicles", {{"amount", "all"}}).ok);
    GIANT_CHECK(state.scene.icicles == 0.25f);
}
