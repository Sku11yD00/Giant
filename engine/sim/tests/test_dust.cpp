// Dust: puffs grow, rise, drift and thin away; work stays bounded.
#include "giant/sim/dust.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace giant;
using namespace giant::sim;

GIANT_TEST("dust: a puff grows, rises, drifts with the wind, thins and goes at the end of its life") {
    Dust dust;
    dust.emit({100.0, 2.0, -50.0}, 4.0f, 0.5f);
    GIANT_CHECK(dust.puffs().size() == 1);
    const DustPuff start = dust.puffs()[0];
    GIANT_CHECK(start.life >= 8.0f && start.life <= 30.0f);
    for (int i = 0; i < 60; ++i) dust.step(0.1f, {5.0f, 0.0f, 0.0f}); // 6 s
    GIANT_CHECK(dust.puffs().size() == 1);
    const DustPuff& p = dust.puffs()[0];
    GIANT_CHECK(p.radius > start.radius * 1.5f);
    GIANT_CHECK(p.density < start.density);
    GIANT_CHECK(p.position.y > start.position.y + 1.0);           // rose
    GIANT_CHECK(p.position.x > start.position.x + 10.0);          // drifted downwind (5 m/s x 0.6 x 6 s)
    GIANT_CHECK(std::abs(p.position.z - start.position.z) < 1e-6); // and only that way
    for (int i = 0; i < 400; ++i) dust.step(0.1f, {});
    GIANT_CHECK(dust.puffs().empty());
    GIANT_CHECK(dust.stats().emitted == 1);
}

GIANT_TEST("dust: emits inside a young puff swell it; bad numbers are left out") {
    Dust dust;
    dust.emit({0.0, 0.0, 0.0}, 10.0f, 0.3f);
    for (int i = 0; i < 20; ++i) dust.emit({2.0 * i / 20.0, 0.0, 1.0}, 3.0f, 0.3f);
    GIANT_CHECK(dust.puffs().size() == 1);
    GIANT_CHECK(dust.stats().merged == 20);
    GIANT_CHECK(dust.puffs()[0].radius >= 10.0f);
    // Outside it: a puff of its own; once old, it takes no more.
    dust.emit({50.0, 0.0, 0.0}, 3.0f, 0.3f);
    GIANT_CHECK(dust.puffs().size() == 2);
    for (int i = 0; i < 20; ++i) dust.step(0.1f, {});
    dust.emit({0.0, 2.0, 0.0}, 3.0f, 0.3f);
    GIANT_CHECK(dust.puffs().size() == 3);
    const usize before = dust.puffs().size();
    dust.emit({NAN, 0.0, 0.0}, 3.0f, 0.3f);
    dust.emit({0.0, 0.0, 0.0}, -1.0f, 0.3f);
    dust.emit({0.0, 0.0, 0.0}, 1.0f, INFINITY);
    GIANT_CHECK(dust.puffs().size() == before);
    for (const DustPuff& p : dust.puffs()) GIANT_CHECK(std::isfinite(p.radius) && std::isfinite(p.density));
}

GIANT_TEST("dust: bounded: at most max_puffs (the faintest give way) and emits_per_step between steps") {
    DustSettings settings;
    settings.max_puffs = 8;
    settings.emits_per_step = 4;
    Dust dust(settings);
    for (int i = 0; i < 10; ++i) dust.emit({100.0 * i, 0.0, 0.0}, 1.0f, 0.1f);
    GIANT_CHECK(dust.puffs().size() == 4);
    GIANT_CHECK(dust.stats().dropped == 6);
    for (int s = 0; s < 3; ++s) {
        dust.step(0.01f, {});
        for (int i = 0; i < 4; ++i) dust.emit({1000.0 + 100.0 * (s * 4 + i), 0.0, 0.0}, 1.0f, 0.1f);
    }
    GIANT_CHECK(dust.puffs().size() == 8);
    // A strong one takes the faintest's place; a faint one is dropped.
    dust.step(0.01f, {});
    const u32 dropped = dust.stats().dropped;
    dust.emit({-500.0, 0.0, 0.0}, 0.5f, 0.01f);
    GIANT_CHECK(dust.stats().dropped == dropped + 1);
    dust.emit({-900.0, 0.0, 0.0}, 20.0f, 0.5f);
    GIANT_CHECK(dust.puffs().size() == 8);
    bool found = false;
    for (const DustPuff& p : dust.puffs()) found = found || p.position.x == -900.0;
    GIANT_CHECK(found);
    // The nearest, nearest surface first.
    std::vector<DustPuff> near;
    dust.nearest({-900.0, 0.0, 30.0}, 3, near);
    GIANT_CHECK(near.size() == 3);
    GIANT_CHECK(near.size() == 3 && near[0].position.x == -900.0);
    dust.clear();
    GIANT_CHECK(dust.puffs().empty());
    dust.nearest({}, 3, near);
    GIANT_CHECK(near.empty());
}

GIANT_TEST("dust: many puffs thrown up in one place are one cloud that still shows what is behind it") {
    Dust dust; // (a building of twenty parts coming down, a puff for each)
    for (int i = 0; i < 20; ++i) dust.emit({0.3 * (i % 5), 0.3 * (i / 5), 0.0}, 3.3f, 1.5f / 3.3f);
    GIANT_CHECK(dust.puffs().size() == 1);
    const DustPuff& p = dust.puffs()[0];
    GIANT_CHECK(p.density * p.radius <= 1.51f);
    GIANT_CHECK(p.density * p.radius >= 1.4f); // (no thinner than one of them)
    // And as it grows it thins, as one puff does.
    const float first = p.density * p.radius;
    for (int i = 0; i < 60; ++i) dust.step(0.1f, {});
    GIANT_CHECK(dust.puffs().size() == 1 && dust.puffs()[0].density * dust.puffs()[0].radius < first);
    // One far denser than that keeps what it was given, spread over what it grew to.
    Dust thick;
    thick.emit({0.0, 0.0, 0.0}, 2.0f, 5.0f);
    thick.emit({1.0, 0.0, 0.0}, 2.0f, 0.2f);
    GIANT_CHECK(std::abs(thick.puffs()[0].density * thick.puffs()[0].radius * thick.puffs()[0].radius - 20.0f) < 0.5f);
}

GIANT_TEST("dust: emits into one puff step after step swell it smoothly, never past what they cover") {
    Dust dust;
    dust.emit({0.0, 0.0, 0.0}, 4.0f, 0.4f);
    float last = dust.puffs()[0].radius;
    for (int i = 0; i < 50; ++i) { // a second of trees landing in it, one a step
        dust.step(1.0f / 60.0f, {});
        dust.emit({0.5, 0.0, 0.0}, 2.0f, 0.4f);
        const float r = dust.puffs()[0].radius;
        GIANT_CHECK(i < 3 || r < last * 1.02f); // no pop (past its first, fastest growth)
        if (i >= 3 && r >= last * 1.02f) std::printf("dust step %d: %f -> %f\n", i, last, r);
        last = r;
    }
    GIANT_CHECK(dust.puffs().size() == 1);
    GIANT_CHECK(last < 8.0f); // 4 m grown for about a second, not compounded
    GIANT_CHECK(dust.puffs()[0].density > 0.1f);
}

GIANT_TEST("dust: emits kept as events with what threw them up, bounded, until taken or cleared") {
    DustSettings settings;
    settings.emits_per_step = 4;
    settings.max_puffs = 1024;
    Dust dust(settings);
    dust.emit({1.0, 2.0, 3.0}, 500.0f, 0.1f, k_dust_earth, DustSource::tree, 1.5f); // past max_radius: kept at it
    dust.emit({1.0, 2.0, 3.0}, 10.0f, 0.1f, k_dust_earth, DustSource::tree); // swelling it: no event
    dust.emit({4000.0, 0.0, 0.0}, 1.0f, 0.1f);
    dust.emit({0.0, 0.0, 0.0}, -1.0f, 0.1f); // bad: no event
    GIANT_CHECK(dust.events().size() == 2);
    GIANT_CHECK(dust.events().size() == 2 && dust.events()[0].source == DustSource::tree &&
                dust.events()[0].at == (DVec3{1.0, 0.5, 3.0}) && dust.events()[0].radius == settings.max_radius);
    GIANT_CHECK(dust.events().size() == 2 && dust.events()[1].source == DustSource::rubble);
    for (int i = 0; i < 4; ++i) dust.emit({-5000.0, 0.0, 10.0 * i}, 1.0f, 0.1f); // one taken, then past emits_per_step: none
    GIANT_CHECK(dust.events().size() == 3);
    dust.clear_events();
    GIANT_CHECK(dust.events().empty() && !dust.puffs().empty());
    // At most k_max_dust_events between takings, the rest counted.
    for (u32 i = 0; i < k_max_dust_events + 10; ++i) {
        dust.step(0.01f, {});
        dust.emit({10000.0 + 100.0 * i, 0.0, 0.0}, 1.0f, 0.1f, k_dust_earth, DustSource::ground);
    }
    GIANT_CHECK(dust.events().size() == k_max_dust_events && dust.stats().events_dropped == 10);
    dust.clear();
    GIANT_CHECK(dust.events().empty());
}

namespace {

// The least light let through along looks from `eye` over the ground `across` metres round the middle, by what
// is drawn: the nearest 32, each as the renderer has it (thinning as (1 - r^2 / R^2)^2).
double least_seen(const Dust& dust, const DVec3& eye, double across) {
    std::vector<DustPuff> near;
    dust.nearest(eye, 32, near);
    double least = 1.0;
    for (int x = -3; x <= 3; ++x) {
        for (int z = -3; z <= 3; ++z) {
            const DVec3 way = DVec3{x * across / 3.0, 0.0, z * across / 3.0} - eye;
            const double length = std::sqrt(dot(way, way));
            constexpr int k_steps = 100;
            double depth = 0.0;
            for (const DustPuff& p : near) {
                for (int k = 0; k < k_steps; ++k) {
                    const DVec3 d = eye + way * ((k + 0.5) / k_steps) - p.position;
                    const double in = 1.0 - dot(d, d) / (static_cast<double>(p.radius) * static_cast<double>(p.radius));
                    if (in > 0.0) depth += static_cast<double>(p.density) * in * in * length / k_steps;
                }
            }
            least = std::min(least, std::exp(-depth));
        }
    }
    return least;
}

} // namespace

GIANT_TEST("dust: a wood going down at a stomp raises a field of clouds one still sees through, all the while") {
    Dust dust;
    // 1,200 trees within 100 m: a foot torn up each (64 a step), then each lands within five seconds.
    constexpr int k_trees = 1200;
    std::vector<DVec3> at;
    for (int i = 0; i < k_trees; ++i) {
        const double r = 100.0 * std::sqrt((i + 0.5) / k_trees);
        const double turn = 2.39996 * i; // (spread evenly)
        at.push_back({r * std::cos(turn), 2.0, r * std::sin(turn)});
    }
    usize most = 0;
    usize leaves = 0;
    std::vector<float> was;
    for (int s = 0; s < 60 * 20; ++s) {
        for (int k = s * 64; k < std::min((s + 1) * 64, k_trees); ++k) {
            dust.emit(at[static_cast<usize>(k * 7 % k_trees)], 3.6f, 0.6f / 3.6f, k_dust_earth, DustSource::ground);
        }
        for (int k = (s - 90) * 6; s >= 90 && k < std::min((s - 89) * 6, k_trees); ++k) {
            dust.emit(at[static_cast<usize>(k * 11 % k_trees)], 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
        }
        for (usize i = 0; i < std::min(was.size(), dust.puffs().size()); ++i) {
            GIANT_CHECK(dust.puffs()[i].radius <= 1.26f * was[i]); // (no cloud leaps, however many land in it)
        }
        for (const DustEvent& e : dust.events()) leaves += e.source == DustSource::tree ? 1 : 0;
        dust.clear_events();
        dust.step(1.0f / 60.0f, {});
        most = std::max(most, dust.puffs().size());
        was.clear();
        for (const DustPuff& p : dust.puffs()) was.push_back(p.radius);
        if (s % 120 == 60) {
            const double over = least_seen(dust, {0.0, 75.0, -150.0}, 80.0);
            GIANT_CHECK(over > 0.3);
            GIANT_CHECK(least_seen(dust, {20.0, 2.0, -60.0}, 80.0) > 0.1);
            if (s == 300) GIANT_CHECK(over < 0.9); // (dust all the same)
        }
    }
    GIANT_CHECK(most < 128);
    GIANT_CHECK(leaves > 20); // (trees landing in a cloud there already still shed leaves)
    for (const DustPuff& p : dust.puffs()) GIANT_CHECK(p.radius < 80.0f && std::isfinite(p.density));
}

GIANT_TEST("dust: a few trees felled near each other, and a crater in a falling wood, keep dust of their own") {
    Dust dust;
    for (int i = 0; i < 6; ++i) { // one every two seconds, 15 m apart
        dust.emit({15.0 * i, 1.0, 0.0}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
        GIANT_CHECK(dust.puffs().size() == static_cast<usize>(i + 1) && dust.stats().merged == 0);
        GIANT_CHECK(dust.puffs().back().radius == 4.5f);
        if (i < 3) {
            for (int k = 0; k < 120; ++k) dust.step(1.0f / 60.0f, {});
        } else {
            dust.step(1.0f / 60.0f, {});
        }
    }
    dust.clear();
    // Building parts all over a street at once are no wood: a puff each.
    for (int i = 0; i < 40; ++i) dust.emit({12.0 * i, 1.0, 0.0}, 4.0f, 0.5f / 4.0f);
    GIANT_CHECK(dust.puffs().size() == 40 && dust.stats().merged == 0);
    dust.clear();
    for (int i = 0; i < 60; ++i) dust.emit({10.0 * (i % 8), 1.0, 10.0 * (i / 8)}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
    GIANT_CHECK(dust.puffs().size() < 40); // (a crowd)
    const auto crater = [&](const DVec3& at, DustSource source) {
        dust.step(1.0f / 60.0f, {});
        const usize clouds = dust.puffs().size();
        dust.emit(at, 6.0f, 1.2f / 6.0f, source == DustSource::ground ? k_dust_earth : k_dust_rubble, source);
        GIANT_CHECK(dust.puffs().size() == clouds + 1); // (its own, in the middle of them)
        for (int i = 0; i < 12; ++i) dust.emit(at + DVec3{18.0, 0.0, 2.0 * i - 12.0}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
        for (const DustPuff& p : dust.puffs()) {
            if (p.position == at) GIANT_CHECK(p.radius == 6.0f && p.density == 1.2f / 6.0f); // (and not thinned by trees landing by it)
        }
    };
    crater({35.0, 1.0, 35.0}, DustSource::ground);
    crater({21.0, 1.0, 52.0}, DustSource::rubble);
    // Two landings in one place: leaves once.
    for (int k = 0; k < 30; ++k) dust.step(1.0f / 60.0f, {});
    const DVec3 middle = dust.puffs().front().position;
    dust.clear_events();
    dust.emit(middle, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
    GIANT_CHECK(dust.events().empty());
    // Three seconds later a tree has its own dust again; and at once after clear().
    for (int k = 0; k < 180; ++k) dust.step(1.0f / 60.0f, {});
    const usize before = dust.puffs().size();
    dust.emit({110.0, 1.0, 35.0}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
    GIANT_CHECK(dust.puffs().size() == before + 1);
    for (int i = 0; i < 60; ++i) dust.emit({10.0 * (i % 8), 1.0, 300.0 + 10.0 * (i / 8)}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
    dust.clear();
    dust.emit({0.0, 1.0, 0.0}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
    dust.emit({15.0, 1.0, 0.0}, 4.5f, 0.5f / 4.5f, k_dust_earth, DustSource::tree);
    GIANT_CHECK(dust.puffs().size() == 2);
}
