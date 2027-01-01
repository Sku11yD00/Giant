// Fish near the camera (fish_schools.h).
#include "../src/fish_schools.h"
#include "../src/scene_render.h"

#include "giant/geometry/clusters.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

world::Water lake(double half, float fish) {
    world::Water w;
    w.name = "lake";
    w.outline = {{-half, -half}, {half, -half}, {half, half}, {-half, half}};
    w.fish = fish;
    return w;
}
// Four metres deep, rising to its shores at `half`.
FishSchools::Ground bowl(double half) {
    return [half](double x, double z) -> std::optional<double> { return -0.15 * std::max(half - std::max(std::fabs(x), std::fabs(z)), -20.0) < -4.0 ? -4.0 : -0.15 * std::max(half - std::max(std::fabs(x), std::fabs(z)), -20.0); };
}

FishSchools::Water of(const std::vector<world::Water>& water) {
    return [&water](double x, double z) { return world::water_at(water, x, z); };
}

} // namespace

GIANT_TEST("fish: eight poses of a tail beat, whole, facing out, the last running into the first") {
    std::vector<geometry::TriangleMesh> poses;
    for (usize p = 0; p < FishSchools::k_poses; ++p) poses.push_back(FishSchools::fish_mesh(p));
    float most = 0.0f;
    for (usize p = 0; p < poses.size(); ++p) {
        const geometry::TriangleMesh& m = poses[p];
        const geometry::TriangleMesh& next = poses[(p + 1) % poses.size()];
        GIANT_CHECK(m.vertices.size() == next.vertices.size() && m.indices == next.indices && m.indices.size() % 3 == 0 && m.indices.size() / 3 < 220);
        double volume = 0.0;
        usize inward = 0;
        for (usize i = 0; i < m.indices.size(); i += 3) {
            const auto &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
            const Vec3 n = cross(b.position - a.position, c.position - a.position);
            volume += static_cast<double>(dot(a.position, n)) / 6.0;
            inward += dot(n, a.normal + b.normal + c.normal) < 0.0f ? 1u : 0u;
        }
        GIANT_CHECK(volume > 0.002 && volume < 0.02 && inward == 0);
        for (usize i = 0; i < m.vertices.size(); ++i) {
            const auto& v = m.vertices[i];
            GIANT_CHECK(std::fabs(length(v.normal) - 1.0f) < 1.0e-3f && std::fabs(length(v.tangent) - 1.0f) < 1.0e-3f && std::fabs(dot(v.normal, v.tangent)) < 1.0e-3f);
            GIANT_CHECK(std::fabs(v.position.x) < 0.2f && std::fabs(v.position.y) < 0.2f && std::fabs(v.position.z) < 0.52f);
            most = std::max(most, length(next.vertices[i].position - v.position));
        }
        geometry::Growing still;
        still.on = false;
        GIANT_CHECK(geometry::build_clusters(m, {}, still).clusters.size() > 0);
    }
    GIANT_CHECK(most > 0.03f && most < 0.1f); // (it moves, and never jumps)
}

GIANT_TEST("fish: they live where it is deep enough, the same each time; none are asked for, or it drains, and they go") {
    std::vector<world::Water> water{lake(60.0, 1.0f)};
    const auto ground = bowl(60.0);
    FishSchools fish;
    const DVec3 eye{0.0, 2.0, 0.0};
    for (int i = 0; i < 900; ++i) {
        fish.update(of(water), ground, eye, {}, {}, 1.0 / 60.0);
        GIANT_CHECK(fish.schools() <= FishSchools::k_most_schools && fish.fish().size() <= FishSchools::k_most_fish);
    }
    GIANT_CHECK(fish.schools() >= 5 && fish.fish().size() >= 20);
    const auto good = [&](const FishSchools& all) {
        usize n = 0;
        for (const FishSchools::Fish& f : all.fish()) {
            const double bed = *ground(f.at.x, f.at.z);
            n += f.at.y < -0.05 && f.at.y > bed && std::isfinite(f.yaw) && std::isfinite(f.pitch) && f.beat >= 0.0f && f.beat < 1.0f ? 1u : 0u;
        }
        return n == all.fish().size();
    };
    GIANT_CHECK(good(fish));
    // Another who comes to the same place finds as many. Where there are too many it settles: none comes and goes.
    FishSchools again;
    for (int i = 0; i < 900; ++i) again.update(of(water), ground, eye, {}, {}, 1.0 / 60.0);
    for (int i = 0; i < 900; ++i) {
        again.update(of(water), ground, eye, {}, {}, 1.0 / 60.0);
        for (const auto& f : again.fish()) GIANT_CHECK(f.grown >= 1.0f);
    }
    GIANT_CHECK(again.schools() == fish.schools() && again.fish().size() == fish.fish().size());
    // Too shallow anywhere: none.
    FishSchools shallow;
    for (int i = 0; i < 60; ++i) shallow.update(of(water), [](double, double) { return std::optional<double>(-0.4); }, eye, {}, {}, 1.0 / 60.0);
    GIANT_CHECK(shallow.schools() == 0);
    // Told to have none, they shrink away; gone far, they go.
    water[0].fish = 0.0f;
    for (int i = 0; i < 120; ++i) fish.update(of(water), ground, eye, {}, {}, 1.0 / 60.0);
    GIANT_CHECK(fish.schools() == 0 && fish.fish().empty());
    again.update(of(water), ground, {4000.0, 2.0, 0.0}, {}, {}, 1.0 / 60.0);
    GIANT_CHECK(again.schools() == 0 && again.fish().empty());
}

GIANT_TEST("fish: they dart from who wades in and come back; what lies still frightens nobody") {
    const std::vector<world::Water> water{lake(60.0, 1.0f)};
    const auto ground = bowl(60.0);
    FishSchools fish;
    const DVec3 eye{0.0, 2.0, 0.0};
    for (int i = 0; i < 600; ++i) fish.update(of(water), ground, eye, {}, {}, 1.0 / 60.0);
    GIANT_CHECK(!fish.fish().empty());
    if (fish.fish().empty()) return;
    const FishSchools::Fish first = fish.fish()[0];
    world::WakeSource wader;
    wader.key = 7;
    wader.half_along = wader.half_across = 0.2f;
    wader.depth = 1.0f;
    const auto nearest = [&](double x, double z) {
        double least = 1.0e9;
        for (const auto& f : fish.fish()) least = std::min(least, std::hypot(f.at.x - x, f.at.z - z));
        return least;
    };
    // One walks through where it is.
    double closest = 1.0e9;
    float fastest = 0.0f;
    for (int i = 0; i < 180; ++i) {
        wader.x = first.at.x - 3.0 + i / 60.0;
        wader.z = first.at.z;
        fish.update(of(water), ground, eye, {&wader, 1}, {}, 1.0 / 60.0);
        if (i > 60) closest = std::min(closest, nearest(wader.x, wader.z));
        for (const auto& f : fish.fish()) fastest = std::max(fastest, std::hypot(f.vx, f.vz));
    }
    std::printf("    someone wades through a school: the nearest fish %.2f m off, the fastest %.2f m/s\n", closest, static_cast<double>(fastest));
    GIANT_CHECK(closest > 0.8 && fastest > 1.2f && fastest < 4.0f);
    // Standing still there, they come back round them.
    for (int i = 0; i < 1800; ++i) fish.update(of(water), ground, eye, {&wader, 1}, {}, 1.0 / 60.0);
    float calm = 0.0f;
    for (const auto& f : fish.fish()) calm = std::max(calm, std::hypot(f.vx, f.vz));
    const double back = std::hypot(fish.fish()[0].at.x - first.at.x, fish.fish()[0].at.z - first.at.z);
    std::printf("    half a minute on: the fastest %.2f m/s, the first fish %.1f m from where it was\n", static_cast<double>(calm), back);
    GIANT_CHECK(calm < 0.7f && back < 9.0);
    // One there all along, come upon still: nobody flees it. A giant is fled from further off.
    FishSchools met;
    for (int i = 0; i < 300; ++i) {
        met.update(of(water), ground, eye, {&wader, 1}, {}, 1.0 / 60.0);
        for (const auto& f : met.fish()) GIANT_CHECK(f.afraid <= 0.0f);
    }
    world::WakeSource foot = wader;
    foot.half_along = foot.half_across = 6.0f;
    float fled = 0.0f;
    for (int i = 0; i < 60; ++i) {
        foot.x = wader.x + i * 0.05;
        met.update(of(water), ground, eye, {}, {&foot, 1}, 1.0 / 60.0);
        for (const auto& f : met.fish()) fled = std::max(fled, f.afraid);
    }
    GIANT_CHECK(fled > 0.0f);
    // Paused: they hold still.
    const DVec3 at = fish.fish()[0].at;
    fish.update(of(water), ground, eye, {&wader, 1}, {}, 0.0);
    GIANT_CHECK(fish.fish()[0].at.x == at.x && fish.fish()[0].at.y == at.y);
}

GIANT_TEST("fish: in a river they hold their place with their heads upstream, none in a torrent") {
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    river.path = {{0.0, -200.0, 14.0f, 0.0f}, {0.0, 200.0, 14.0f, 0.0f}};
    river.flow = 0.8f;
    river.fish = 1.0f;
    std::vector<world::Water> water{river};
    const auto ground = [](double x, double) -> std::optional<double> { return -1.5 + 0.03 * x * x; };
    FishSchools fish;
    for (int i = 0; i < 1800; ++i) fish.update(of(water), ground, {0.0, 2.0, 0.0}, {}, {}, 1.0 / 60.0);
    GIANT_CHECK(!fish.fish().empty());
    usize upstream = 0;
    for (const auto& f : fish.fish()) {
        const std::optional<world::WaterHere> here = world::water_at(water, f.at.x, f.at.z);
        GIANT_CHECK(here.has_value());
        if (here) upstream += std::sin(f.yaw) * here->flow_x + std::cos(f.yaw) * here->flow_z < 0.0f ? 1u : 0u;
        GIANT_CHECK(std::fabs(f.at.z) < FishSchools::k_reach + 20.0);
    }
    // Minutes on none has stranded on its banks.
    for (int i = 0; i < 20000; ++i) {
        fish.update(of(water), ground, {0.0, 2.0, 0.0}, {}, {}, 1.0 / 60.0);
        for (const auto& f : fish.fish()) GIANT_CHECK(std::isfinite(f.level) && f.at.y < f.level && f.at.y > *ground(f.at.x, f.at.z));
    }
    GIANT_CHECK(upstream * 10 >= fish.fish().size() * 9);
    water[0].flow = 4.0f;
    for (int i = 0; i < 300; ++i) fish.update(of(water), ground, {0.0, 2.0, 0.0}, {}, {}, 1.0 / 60.0);
    GIANT_CHECK(fish.schools() == 0);
}

GIANT_TEST("fish: on a sea they go up and down with its swell, never out of it") {
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.fish = 1.0f;
    double t = 0.0;
    const FishSchools::Water swell = [&](double x, double) -> std::optional<world::WaterHere> {
        world::WaterHere here;
        here.water = &sea;
        here.level = static_cast<float>(1.5 * std::sin(0.1 * x - 0.9 * t));
        return here;
    };
    FishSchools fish;
    double least = 1.0e9;
    for (int i = 0; i < 1200; ++i, t += 1.0 / 60.0) {
        fish.update(swell, [](double, double) { return std::optional<double>(-6.0); }, {}, {}, {}, 1.0 / 60.0);
        for (const auto& f : fish.fish()) least = std::min(least, static_cast<double>(swell(f.at.x, f.at.z)->level) - f.at.y);
    }
    GIANT_CHECK(fish.fish().size() > 20 && least > 0.1);
}

GIANT_TEST("fish: wild cameras, water, steps and movers break nothing; the frame's own lists come back as they were") {
    std::mt19937 rng(5);
    const auto u = [&rng](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    FishSchools fish;
    DVec3 eye{0.0, 2.0, 0.0};
    SceneFrame frame;
    frame.instances.resize(3);
    frame.materials.resize(2);
    frame.cells.resize(1);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    std::vector<world::Water> water{lake(60.0, 1.0f)};
    usize seen = 0;
    for (int i = 0; i < 4000; ++i) {
        if (i % 50 == 0) {
            water[0] = lake(u(5.0, 90.0), static_cast<float>(u(0.0, 1.0)));
            water[0].level = static_cast<float>(u(-3.0, 3.0));
        }
        eye.x += u(-3.0, 3.0);
        eye.z += u(-3.0, 3.0);
        std::vector<world::WakeSource> movers(static_cast<usize>(u(0.0, 6.0)));
        for (usize k = 0; k < movers.size(); ++k) {
            movers[k].key = k;
            movers[k].x = u(0.0, 1.0) < 0.05 ? nan : eye.x + u(-30.0, 30.0);
            movers[k].z = eye.z + u(-30.0, 30.0);
            movers[k].half_along = static_cast<float>(u(0.0, 1.0) < 0.05 ? nan : u(0.0, 4.0));
        }
        const double step = u(0.0, 1.0) < 0.1 ? 0.0 : (u(0.0, 1.0) < 0.02 ? nan : u(0.001, 0.3));
        fish.update(of(water), u(0.0, 1.0) < 0.5 ? bowl(40.0) : FishSchools::Ground{}, u(0.0, 1.0) < 0.01 ? DVec3{nan, 0.0, 0.0} : eye, movers, {}, step);
        for (const auto& f : fish.fish()) {
            GIANT_CHECK(std::isfinite(f.at.x) && std::isfinite(f.at.y) && std::isfinite(f.at.z) && std::isfinite(f.yaw) && std::isfinite(f.pitch) &&
                        f.grown >= 0.0f && f.grown <= 1.0f && f.school < fish.schools() && std::hypot(f.vx, f.vz) < 4.0f);
        }
        seen = std::max(seen, fish.fish().size());
        // (Meshes not made: nothing added.)
        fish.add_to(frame);
        GIANT_CHECK(frame.instances.size() == 3 && frame.materials.size() == 2 && frame.cells.size() == 1);
        fish.take_from(frame);
    }
    GIANT_CHECK(seen > 20);
    fish.clear();
    GIANT_CHECK(fish.fish().empty() && fish.schools() == 0);
}

GIANT_TEST("fish: drawn as a cell of their own at the frame's end, two materials, and taken off again; lists made anew are left alone") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    FishSchools fish;
    fish.make_meshes(*renderer);
    const std::vector<world::Water> water{lake(60.0, 1.0f)};
    for (int i = 0; i < 120; ++i) fish.update(of(water), bowl(60.0), {}, {}, {}, 1.0 / 60.0);
    SceneFrame frame;
    frame.instances.resize(3);
    frame.materials.resize(2);
    frame.cells.resize(1);
    u64 before = 0;
    for (int i = 0; i < 3; ++i) {
        fish.add_to(frame);
        GIANT_CHECK(frame.instances.size() == 3 + FishSchools::k_most_fish && frame.materials.size() == 4 && frame.cells.size() == 2);
        const render::CellRange& cell = frame.cells.back();
        GIANT_CHECK(cell.first == 3 && cell.count == FishSchools::k_most_fish && cell.version > before && cell.prev_version == before);
        before = cell.version;
        for (usize k = 3; k < frame.instances.size(); ++k) {
            const render::Instance& one = frame.instances[k];
            GIANT_CHECK(one.moves && (one.material == 2 || one.material == 3) && (renderer->mesh(one.mesh) != nullptr) == (k - 3 < fish.fish().size()));
        }
    }
    fish.take_from(frame);
    GIANT_CHECK(frame.instances.size() == 3 && frame.materials.size() == 2 && frame.cells.size() == 1);
    // None shown, or none there: as many places, all of them holes.
    fish.add_to(frame, false);
    GIANT_CHECK(frame.instances.size() == 3 + FishSchools::k_most_fish && frame.materials.size() == 4 && frame.instances[3].mesh == render::k_no_mesh);
    fish.clear();
    fish.add_to(frame);
    GIANT_CHECK(frame.instances.size() == 3 + FishSchools::k_most_fish && frame.instances[3].mesh == render::k_no_mesh && frame.instances[3].moves);
    frame.instances.assign(5, {});
    frame.materials.assign(5, {});
    frame.cells.assign(5, {});
    fish.take_from(frame);
    GIANT_CHECK(frame.instances.size() == 5 && frame.materials.size() == 5 && frame.cells.size() == 5);
}
