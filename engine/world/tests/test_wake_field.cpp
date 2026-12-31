// The waves what moves in the water makes (world/wake_field.h).
#include "giant/world/wake_field.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {

WakeSource round_one(u64 key, double x, double z, float half, float depth) { return {key, x, z, half, half, 0.0f, depth}; }

// The highest wave round a circle about (0, 0).
float round_circle(const WakeField& f, double radius) {
    float most = 0.0f;
    for (int a = 0; a < 48; ++a) most = std::max(most, std::fabs(f.height(radius * std::cos(a * 0.1309), radius * std::sin(a * 0.1309))));
    return most;
}

} // namespace

GIANT_TEST("wake field: still things in still water make nothing, and it sleeps") {
    const auto f = std::make_unique<WakeField>();
    f->update(0.0, 0.0, 0.0f, 0.0f, {}, 1);
    GIANT_CHECK(!f->awake() && f->version() == 0);
    f->update(0.0, 0.0, 0.0f, 0.0f, {}, 1);
    const std::vector<WakeSource> one = {round_one(7, 1.0, 1.0, 0.3f, 1.0f)};
    f->update(0.0, 0.0, 0.0f, 0.0f, one, 1);
    GIANT_CHECK(f->awake()); // (it went in)
    for (int i = 0; i < 4000 && f->awake(); ++i) f->update(0.0, 0.0, 0.0f, 0.0f, one, 6);
    GIANT_CHECK(!f->awake());
    const u64 then = f->version();
    f->update(0.0, 0.0, 0.0f, 0.0f, one, 1);
    f->update(3.0, 0.0, 0.0f, 0.0f, one, 1); // (the view moved: still nothing)
    GIANT_CHECK(!f->awake() && f->version() == then);
    // Water running past it: awake.
    f->update(0.0, 0.0, 1.0f, 0.0f, one, 1);
    GIANT_CHECK(f->awake());
}

GIANT_TEST("wake field: a ring runs out at its waves' own speed, alike every way, and dies at the edge") {
    const auto f = std::make_unique<WakeField>();
    const std::vector<WakeSource> one = {round_one(1, 0.0, 0.0, 0.3f, 0.5f)};
    f->update(0.0, 0.0, 0.0f, 0.0f, {}, 1);
    f->update(0.0, 0.0, 0.0f, 0.0f, one, 1);
    // Every wave the splash holds runs its energy out at half its own speed: 0.5 sqrt(g / k). Two seconds on,
    // nothing longer than a few metres is left inside a metre, and the train's front has passed two.
    for (int i = 0; i < 120; ++i) f->update(0.0, 0.0, 0.0f, 0.0f, one, 1);
    const float in = round_circle(*f, 0.4), train = std::max({round_circle(*f, 1.6), round_circle(*f, 2.0), round_circle(*f, 2.4)});
    float least = 1e9f, most = 0.0f;
    for (int a = 0; a < 24; ++a) {
        // (The strength along each way out: the squares' samples lie along x and z, the waves must not.)
        float sum = 0.0f;
        for (int r = 0; r < 60; ++r) {
            const float h = f->height((1.0 + 0.05 * r) * std::cos(a * 0.2618), (1.0 + 0.05 * r) * std::sin(a * 0.2618));
            sum += h * h;
        }
        least = std::min(least, sum);
        most = std::max(most, sum);
    }
    std::printf("    two seconds on: %.1f mm at 0.4 m, %.1f mm in the train; ways %.3f of the most\n", 1000.0 * in, 1000.0 * train, least / most);
    GIANT_CHECK(train > 0.002f && train > 1.5f * in && least > 0.9f * most);
    // Half a minute on, all of it has run out and nothing came back in on the other side.
    for (int i = 0; i < 300; ++i) f->update(0.0, 0.0, 0.0f, 0.0f, one, 6);
    float left = 0.0f;
    for (int r = 0; r < 30; ++r) left = std::max(left, round_circle(*f, r));
    std::printf("    half a minute on: %.3f mm\n", 1000.0 * left);
    GIANT_CHECK(left < 1.5e-4f); // (still water, as it counts it)
}

GIANT_TEST("wake field: what falls in throws a ring by its speed, once; bobbing, or in a puddle, it throws none") {
    // A crate 0.6 m across, a third as heavy as water, dropped in at a speed (m/s) and left to bob: the highest its
    // ring stands 1.5 m out in three seconds, and the most foam.
    struct Splash {
        float ring = 0.0f;
        bool foam = false;
    };
    const auto drop = [](double speed, bool tell, u32 steps, float bed) {
        const auto f = std::make_unique<WakeField>();
        f->update(0.0, 0.0, 0.0f, 0.0f, {}, 1);
        double y = 0.3, v = -speed;
        Splash out;
        for (int i = 0; i < 180; i += static_cast<int>(steps)) {
            for (u32 step = 0; step < steps; ++step) {
                const double in = std::clamp((0.3 - y) / 0.6, 0.0, 1.0);
                v = (v + (-9.81 + 9.81 * in / 0.37) / 60.0) / (1.0 + (4.0 + 3.0 * std::fabs(v)) * in / 60.0);
                y += v / 60.0;
                if (0.3 - y > static_cast<double>(bed)) {
                    y = 0.3 - static_cast<double>(bed);
                    v = 0.0;
                }
            }
            std::vector<WakeSource> one;
            if (y < 0.3) {
                one.push_back(round_one(1, 0.0, 0.0, 0.3f, static_cast<float>(0.3 - y)));
                one[0].under = static_cast<float>(std::max(-y - 0.3, 0.0));
                one[0].fall = tell ? static_cast<float>(std::max(-v, 0.0)) : 0.0f;
            }
            f->update(0.0, 0.0, 0.0f, 0.0f, one, steps);
            out.ring = std::max(out.ring, round_circle(*f, 1.5));
            for (usize s = 0; s < static_cast<usize>(k_wake_size) * k_wake_size; ++s) out.foam = out.foam || f->field(0)[s * 4 + 2] != 0;
        }
        return out;
    };
    const Splash plain = drop(7.0, false, 1, 10.0f), slow = drop(2.0, true, 1, 10.0f), fast = drop(7.0, true, 1, 10.0f);
    const Splash late = drop(7.0, true, 4, 10.0f), faster = drop(40.0, true, 4, 10.0f), puddle = drop(7.0, true, 1, 0.05f);
    const Splash bob = drop(0.3, true, 1, 10.0f), bob_plain = drop(0.3, false, 1, 10.0f);
    const bool right = fast.ring > 1.7f * plain.ring && fast.ring > 1.2f * slow.ring && slow.ring > bob.ring && fast.ring > 0.025f && fast.ring < 0.1f &&
                       std::fabs(late.ring - fast.ring) < 0.3f * fast.ring && faster.ring > 0.7f * fast.ring && faster.ring < 2.0f * fast.ring &&
                       puddle.ring < 0.4f * fast.ring && bob.ring == bob_plain.ring;
    if (!right)
        for (const Splash* s : {&plain, &slow, &fast, &late, &faster, &puddle, &bob, &bob_plain}) std::printf("    ring %.1f mm\n", static_cast<double>(s->ring) * 1000.0);
    GIANT_CHECK(right);
    GIANT_CHECK(fast.foam && faster.foam && !plain.foam && !bob.foam);
    // In a current its hole is carried down with the water: the ring's middle where the water it fell in is now,
    // however many steps an update takes.
    for (const u32 steps : {1u, 6u}) {
        const auto f = std::make_unique<WakeField>();
        f->update(0.0, 0.0, 3.0f, 0.0f, {}, 1);
        std::vector<WakeSource> one = {round_one(1, 0.0, 0.0, 0.05f, 0.3f)};
        one[0].fall = 7.0f;
        f->update(0.0, 0.0, 3.0f, 0.0f, one, steps);
        double by = 0.0, all = 0.0;
        for (double x = -1.0; x < 1.0; x += 0.05) {
            const double h = std::fabs(static_cast<double>(f->height(x, 0.0)));
            by += h * h * x;
            all += h * h;
        }
        GIANT_CHECK(all > 0.0 && std::fabs(by / all) < 0.04);
        // And what lies as it did sleeps, whatever its fall says.
        for (int i = 0; i < 4000 && f->awake(); ++i) f->update(0.0, 0.0, 0.0f, 0.0f, one, 6);
        f->update(0.0, 0.0, 0.0f, 0.0f, one, 1);
        const u64 then = f->version();
        one[0].fall = 0.02f;
        f->update(0.0, 0.0, 0.0f, 0.0f, one, 1);
        GIANT_CHECK(!f->awake() && f->version() == then);
    }
}

GIANT_TEST("wake field: a boat's wake is Kelvin's V whatever its speed") {
    for (const double speed : {2.5, 4.0}) {
        const auto f = std::make_unique<WakeField>();
        std::vector<WakeSource> boat = {{1, 0.0, 0.0, 1.2f, 0.5f, 0.0f, 0.3f}}; // (along z)
        double z = 0.0;
        for (int i = 0; i < 1200; ++i) {
            z += speed / 60.0;
            boat[0].z = z;
            f->update(0.0, z, 0.0f, 0.0f, boat, 1);
        }
        // Behind it, the waves' strength across: inside 19.5 degrees, not past them.
        double in = 0.0, out = 0.0;
        for (double back = 10.0; back < 22.0; back += 0.2) {
            for (double degrees = 0.0; degrees < 60.0; degrees += 1.0) {
                const double x = back * std::tan(degrees * 0.0174533);
                const double h = static_cast<double>(f->height(x, z - back));
                (degrees < 23.0 ? in : out) += h * h / (degrees < 23.0 ? 23.0 : 37.0);
            }
        }
        std::printf("    %.1f m/s: past the V %.4f of the waves inside it\n", speed, out / in);
        GIANT_CHECK(in > 1e-5 && out < 0.05 * in);
    }
}

GIANT_TEST("wake field: a current past what stands is it moving through still water") {
    const auto moving = std::make_unique<WakeField>();
    const auto standing = std::make_unique<WakeField>();
    std::vector<WakeSource> one = {round_one(1, 0.0, 0.0, 0.4f, 0.8f)};
    const std::vector<WakeSource> still = one;
    double z = 0.0;
    for (int i = 0; i < 240; ++i) {
        moving->update(0.0, z, 0.0f, 0.0f, one, 1);
        standing->update(0.0, 0.0, 0.0f, 1.5f, still, 1);
        z -= 1.5 / 60.0;
        one[0].z = z;
    }
    z += 1.5 / 60.0;
    double off = 0.0, of = 0.0;
    for (double x = -3.0; x <= 3.0; x += 0.21) {
        for (double b = -2.0; b <= 5.0; b += 0.21) {
            const double a = static_cast<double>(moving->height(x, z + b)), c = static_cast<double>(standing->height(x, b));
            off += (a - c) * (a - c);
            of += a * a;
        }
    }
    std::printf("    apart by %.4f of it\n", std::sqrt(off / of));
    GIANT_CHECK(of > 0.0 && std::sqrt(off / of) < 0.1);
}

GIANT_TEST("wake field: the view moving changes no wave, and the foam stays on its water") {
    const auto still = std::make_unique<WakeField>();
    const auto moved = std::make_unique<WakeField>();
    std::vector<WakeSource> one = {{1, 0.0, 0.0, 0.6f, 0.3f, 0.7f, 0.3f}};
    for (int i = 0; i < 90; ++i) {
        one[0].x = 3.0 / 60.0 * i - 2.0;
        still->update(0.0, 0.0, 0.0f, 0.4f, one, 1);
        moved->update(-1.0 + 0.031 * i, 0.017 * i, 0.0f, 0.4f, one, 1);
    }
    float off = 0.0f, most = 0.0f;
    for (double x = -2.0; x <= 3.0; x += 0.1) {
        for (double y = -2.0; y <= 2.0; y += 0.1) {
            most = std::max(most, std::fabs(still->height(x, y)));
            off = std::max(off, std::fabs(still->height(x, y) - moved->height(x, y)));
        }
    }
    std::printf("    apart by %.2f mm of %.1f mm\n", 1000.0 * off, 1000.0 * most);
    GIANT_CHECK(most > 0.005f && off < 0.05f * most);
    const auto foam = [](const WakeField& f) {
        double sum = 0.0;
        const auto o = f.field(0);
        for (usize i = 0; i < static_cast<usize>(k_wake_size) * k_wake_size; ++i) sum += o[i * 4 + 2] > 0x3000 ? 1.0 : 0.0;
        return sum;
    };
    GIANT_CHECK(foam(*still) > 50.0 && std::fabs(foam(*still) - foam(*moved)) < 0.05 * foam(*still));
}

GIANT_TEST("wake field: what is far off, or one of too many, makes no waves by being followed or let go") {
    const auto f = std::make_unique<WakeField>();
    // In the water when first looked at: it did not fall in.
    std::vector<WakeSource> many;
    for (u64 k = 0; k < 90; ++k) many.push_back(round_one(k, -9.0 + 0.2 * static_cast<double>(k), 1.0, 0.3f, 0.5f));
    f->update(-9.0, 0.0, 0.0f, 0.0f, many, 1);
    GIANT_CHECK(!f->awake() && f->version() == 0);
    // The view passes along them: others are the nearest, and none has moved.
    for (int i = 0; i < 60; ++i) f->update(-9.0 + 0.3 * i, 0.0, 0.0f, 0.0f, many, 1);
    for (int i = 0; i < 20; ++i) f->update(9.0 + 5.0 * i, 0.0, 0.0f, 0.0f, many, 1); // (out of reach, and back)
    f->update(0.0, 0.0, 0.0f, 0.0f, many, 1);
    GIANT_CHECK(!f->awake() && f->version() == 0);
    // Something moving a hundred metres off, in a river: nothing to make here.
    std::vector<WakeSource> far = many;
    far.push_back(round_one(500, 100.0, 0.0, 0.5f, 0.5f));
    for (int i = 0; i < 20; ++i) {
        far.back().x += 0.05;
        f->update(0.0, 0.0, 0.0f, 0.0f, far, 1);
    }
    GIANT_CHECK(f->version() == 0);
    // One of them lifted out: that is a wave.
    many.erase(many.begin() + 45);
    f->update(0.0, 0.0, 0.0f, 0.0f, many, 1);
    GIANT_CHECK(f->awake());
}

GIANT_TEST("wake field: a view keeping up with a fast boat sees its foam behind it alone") {
    for (const bool along_x : {false, true}) {
        const auto f = std::make_unique<WakeField>();
        float ahead = 0.0f, behind = 0.0f;
        std::vector<WakeSource> boat = {{1, 0.0, 0.0, 1.2f, 0.5f, along_x ? 1.5707963f : 0.0f, 0.3f}};
        for (int i = 0; i < 80; ++i) {
            const double at = i * 12.0 / 30.0;
            (along_x ? boat[0].x : boat[0].z) = at;
            f->update(boat[0].x, boat[0].z, 0.0f, 0.0f, boat, 2);
        }
        const double x = boat[0].x, z = boat[0].z;
        const auto foam_at = [&f](double px, double pz) {
            const auto sample = [](double p) { return static_cast<usize>(static_cast<long long>(std::floor(p / static_cast<double>(k_wake_cells[0]))) & 255); };
            const u16 h = f->field(0)[(sample(pz) * k_wake_size + sample(px)) * 4 + 2];
            return h < 0x0400 ? 0.0f : std::ldexp(1.0f + static_cast<float>(h & 0x3ff) / 1024.0f, (h >> 10) - 15);
        };
        for (double d = 2.0; d < 7.5; d += 0.1) {
            ahead = std::max(ahead, along_x ? foam_at(x + d, z) : foam_at(x, z + d));
            behind = std::max(behind, along_x ? foam_at(x - d, z) : foam_at(x, z - d));
        }
        std::printf("    foam ahead %.3f, behind %.3f\n", static_cast<double>(ahead), static_cast<double>(behind));
        GIANT_CHECK(ahead == 0.0f && behind > 0.3f);
    }
}

GIANT_TEST("wake field: thrown anything it stays finite, sleeps again, and the same is the same") {
    u32 seed = 12345;
    const auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0;
    };
    const auto a = std::make_unique<WakeField>();
    const auto b = std::make_unique<WakeField>();
    JobSystem jobs(2);
    std::vector<WakeSource> list;
    for (int i = 0; i < 150; ++i) {
        list.clear();
        const u32 count = static_cast<u32>(next() * 100.0);
        for (u32 k = 0; k < count; ++k) {
            const double bad = next();
            const float nan = std::numeric_limits<float>::quiet_NaN();
            list.push_back({static_cast<u64>(next() * 60.0), next() * 200.0 - 100.0, next() * 200.0 - 100.0,
                            bad < 0.02 ? nan : static_cast<float>(next() * 12.0), bad > 0.98 ? 0.0f : static_cast<float>(next() * 3.0),
                            static_cast<float>(next() * 7.0), static_cast<float>(next() * 20.0)});
        }
        const double x = i % 40 == 39 ? 1e6 * next() : next() * 20.0, z = next() * 20.0;
        const float run = i % 50 == 49 ? 1e9f : static_cast<float>(next() * 6.0);
        const u32 steps = static_cast<u32>(next() * 9.0);
        a->update(x, z, run, -run, list, steps);
        b->begin(x, z, run, -run, list, steps, jobs);
        b->finish(jobs);
        for (u32 q = 0; q < k_wake_fields; ++q) {
            const auto fa = a->field(q), fb = b->field(q);
            bool same = true, finite = true;
            for (usize s = 0; s < fa.size(); ++s) {
                same = same && fa[s] == fb[s];
                finite = finite && (fa[s] & 0x7c00u) != 0x7c00u;
            }
            GIANT_CHECK(same && finite);
        }
    }
    for (int i = 0; i < 3000 && a->awake(); ++i) a->update(0.0, 0.0, 0.0f, 0.0f, {}, 6);
    GIANT_CHECK(!a->awake());
    const auto start = std::chrono::steady_clock::now();
    const std::vector<WakeSource> one = {round_one(1, 0.0, 0.0, 0.4f, 0.8f)};
    for (int i = 0; i < 30; ++i) b->update(0.0, 0.0, 1.0f, 0.0f, one, 1);
    std::printf("    both squares, one step: %.2f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 30.0);
}
