// Following a path: corners in turn, slowing to stop at the end; two
// walkers meeting in a corridor pass each other, neither stopping.
#include "giant/nav/follow.h"

#include "giant_test.h"

#include "giant/core/text_files.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::nav;

namespace {

double flat(const DVec3& a, const DVec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }

} // namespace

GIANT_TEST("follow: walks the corners in turn at its speed, slows and stops at the end") {
    PathFollower f;
    f.set_path({{0, 0, 0}, {10, 0, 0}, {10, 0, 10}});
    GIANT_CHECK(f.corner() == 1);
    FollowSettings s;
    DVec3 at{0, 0, 0};
    bool arrived = false;
    float fastest = 0.0f;
    usize reached = 0;
    for (int k = 0; k < 2000 && !arrived; ++k) {
        const Steering st = f.steer(at, {}, s);
        arrived = st.arrived;
        fastest = std::max(fastest, length(st.velocity));
        at = at + DVec3{st.velocity.x, 0.0, st.velocity.z} * (1.0 / 60.0);
        reached = std::max(reached, f.corner());
    }
    GIANT_CHECK(arrived);
    GIANT_CHECK(reached == 2);
    GIANT_CHECK(flat(at, {10, 0, 10}) <= s.arrive + 1e-3);
    GIANT_CHECK(std::fabs(fastest - s.speed) < 1e-3);
    GIANT_CHECK(f.remaining(at) < 0.3);
    // No path: arrived; NaN: nothing.
    PathFollower none;
    GIANT_CHECK(none.steer({}, {}, s).arrived);
    GIANT_CHECK(length(f.steer({NAN, 0, 0}, {}, s).velocity) == 0.0f);
}

GIANT_TEST("follow: two meeting head on pass each other, kept apart, and both arrive") {
    PathFollower a, b;
    a.set_path({{0, 0, 0}, {20, 0, 0}});
    b.set_path({{20, 0, 0}, {0, 0, 0}});
    FollowSettings s;
    DVec3 pa{0, 0, 0}, pb{20, 0, 0};
    Vec3 va{}, vb{};
    double closest = 1e9;
    bool da = false, db = false;
    for (int k = 0; k < 6000 && !(da && db); ++k) {
        const Neighbour nb{pb, vb, s.radius}, na{pa, va, s.radius};
        const Steering sa = a.steer(pa, {&nb, 1}, s);
        const Steering sb = b.steer(pb, {&na, 1}, s);
        da = da || sa.arrived;
        db = db || sb.arrived;
        va = sa.velocity;
        vb = sb.velocity;
        pa = pa + DVec3{va.x, 0.0, va.z} * (1.0 / 60.0);
        pb = pb + DVec3{vb.x, 0.0, vb.z} * (1.0 / 60.0);
        closest = std::min(closest, flat(pa, pb));
    }
    GIANT_CHECK(da && db);
    GIANT_CHECK(closest > 2.0 * s.radius); // never walked into each other
    GIANT_CHECK(flat(pa, {20, 0, 0}) < 0.5 && flat(pb, {0, 0, 0}) < 0.5);
}

GIANT_TEST("follow: a hairpin is walked round, not cut; two sent to one spot both come to rest there") {
    PathFollower f;
    f.set_path({{0, 0, 0}, {10, 0, 0}, {0, 0, 1.5}});
    FollowSettings s;
    const Steering first = f.steer({0, 0, 0}, {}, s);
    GIANT_CHECK(f.corner() == 1 && first.velocity.x > 1.0f); // along the first leg, not at the wall
    DVec3 at{0, 0, 0};
    bool turned = false;
    for (int k = 0; k < 3000; ++k) {
        const Steering st = f.steer(at, {}, s);
        if (st.arrived) break;
        if (f.corner() == 2) {
            turned = true;
            GIANT_CHECK(at.x > 9.0); // turned at the far end
            break;
        }
        at = at + DVec3{st.velocity.x, 0.0, st.velocity.z} * (1.0 / 60.0);
    }
    GIANT_CHECK(turned);

    PathFollower a, b;
    a.set_path({{0, 0, 0}, {10, 0, 0}});
    b.set_path({{0, 0, 3}, {10, 0, 0}});
    DVec3 pa{0, 0, 0}, pb{0, 0, 3};
    Vec3 va{}, vb{};
    bool da = false, db = false;
    for (int k = 0; k < 6000 && !(da && db); ++k) {
        const Neighbour nb{pb, vb, s.radius}, na{pa, va, s.radius};
        const Steering sa = da ? Steering{{}, true} : a.steer(pa, {&nb, 1}, s);
        const Steering sb = db ? Steering{{}, true} : b.steer(pb, {&na, 1}, s);
        da = sa.arrived;
        db = sb.arrived;
        va = sa.velocity;
        vb = sb.velocity;
        pa = pa + DVec3{va.x, 0.0, va.z} * (1.0 / 60.0);
        pb = pb + DVec3{vb.x, 0.0, vb.z} * (1.0 / 60.0);
    }
    GIANT_CHECK(da && db);
    GIANT_CHECK(std::hypot(pa.x - 10.0, pa.z) < 1.5 && std::hypot(pb.x - 10.0, pb.z) < 1.5);
}

GIANT_TEST("follow: one walking past the end holds nothing up; one standing beside it is walked up to") {
    FollowSettings s;
    PathFollower f;
    f.set_path({{0, 0, 0}, {10, 0, 0}});
    // Someone crossing the end, moving: no stop short.
    const Neighbour passing{{10.0, 0.0, 0.5}, {0.0f, 0.0f, 1.4f}, s.radius};
    const Steering st = f.steer({9.5, 0, 0}, {&passing, 1}, s);
    GIANT_CHECK(!st.arrived);
    // Someone standing a metre beside the end: not in the way, walked on to the end.
    const Neighbour beside{{10.0, 0.0, 1.2}, {}, s.radius};
    DVec3 at{0, 0, 0};
    bool arrived = false;
    for (int k = 0; k < 3000 && !arrived; ++k) {
        const Steering x = f.steer(at, {&beside, 1}, s);
        arrived = x.arrived;
        at = at + DVec3{x.velocity.x, 0.0, x.velocity.z} * (1.0 / 60.0);
    }
    GIANT_CHECK(arrived && std::hypot(at.x - 10.0, at.z) < 0.6);
}

GIANT_TEST("follow: one of its crowd standing on its end sends it to the free place beside nearest the end; one standing in the way elsewhere is stepped round") {
    FollowSettings s;
    PathFollower f;
    f.set_path({{0, 0, 0}, {40, 0, 0}});
    // One standing beside the way, far from the end: nothing to do with where it stops.
    const Neighbour standing{{1.2, 0.0, 0.3}, {}, s.radius};
    GIANT_CHECK(!f.steer({0, 0, 0}, {&standing, 1}, s).arrived);
    DVec3 at{0, 0, 0};
    bool arrived = false;
    double nearest = 100.0;
    for (int k = 0; k < 6000 && !arrived; ++k) {
        const Steering x = f.steer(at, {&standing, 1}, s);
        arrived = x.arrived;
        at = at + DVec3{x.velocity.x, 0.0, x.velocity.z} * (1.0 / 60.0);
        nearest = std::min(nearest, std::hypot(at.x - standing.position.x, at.z - standing.position.z));
    }
    GIANT_CHECK(arrived && std::hypot(at.x - 40.0, at.z) < 0.3 && nearest > 0.3);
    // One standing on the end: it walks to the place beside that one on its own side, a hand's width clear, and stops there.
    const Neighbour at_end{{40.0, 0.0, 0.0}, {}, s.radius};
    const auto walk = [&](DVec3 from, const Neighbour& n, const FollowSettings& with, int steps = 6000) {
        PathFollower g;
        g.set_path({from, {40, 0, 0}});
        bool done = false;
        for (int k = 0; k < steps && !done; ++k) {
            const Steering x = g.steer(from, {&n, 1}, with);
            done = x.arrived;
            from = from + DVec3{x.velocity.x, 0.0, x.velocity.z} * (1.0 / 60.0);
            // (Bodies do not pass through one another.)
            const double gap = std::hypot(from.x - n.position.x, from.z - n.position.z), touch = static_cast<double>(with.radius + n.radius);
            if (gap < touch && gap > 1e-9) from = n.position + (from - n.position) * (touch / gap);
        }
        return std::pair<DVec3, bool>{from, done};
    };
    const double apart = static_cast<double>(2.0f * s.radius + k_beside);
    auto [stood, done] = walk({30, 0, 0}, at_end, s);
    GIANT_CHECK(done && std::fabs(std::hypot(stood.x - 40.0, stood.z) - apart) < 0.11 && stood.x < 40.0 && std::fabs(stood.z) < 0.11);
    // Come from the north east: the place on that side (60 degrees round), not round to the west.
    std::tie(stood, done) = walk({44, 0, 7}, at_end, s);
    GIANT_CHECK(done && std::fabs(std::hypot(stood.x - 40.0, stood.z) - apart) < 0.11 && stood.x > 40.0 && stood.z > 0.5);
    // One not of its crowd on its end (in line somewhere, or sent there itself for something else): no place
    // beside it is this one's, and it does not end the walk: it comes up against it and walks still.
    Neighbour other = at_end;
    other.in_line = true;
    std::tie(stood, done) = walk({30, 0, 0}, other, s, 1200);
    GIANT_CHECK(!done && std::hypot(stood.x - 40.0, stood.z) < 1.2);
    // One only passing over its end (walking): not standing there; it walks on to its end.
    Neighbour passing = at_end;
    passing.velocity = {0.0f, 0.0f, 1.0f};
    GIANT_CHECK(!f.steer({39.0, 0, 0}, {&passing, 1}, s).arrived);
    // `pack` 0 (a stretch of a longer way): never sent beside.
    FollowSettings stretch = s;
    stretch.pack = 0.0f;
    std::tie(stood, done) = walk({30, 0, 0}, at_end, stretch, 1200);
    GIANT_CHECK(!done);
    // All six places beside the one on its end taken: the ring's own outer places are free, and it
    // takes one of those, the nearest the end on its side.
    std::vector<Neighbour> ring{at_end};
    for (int k = 0; k < 6; ++k) {
        const double a = k * 1.0471975511965976;
        ring.push_back({{40.0 + apart * std::cos(a), 0.0, apart * std::sin(a)}, {}, s.radius});
    }
    PathFollower g;
    g.set_path({{30, 0, 0}, {40, 0, 0}});
    DVec3 from{30, 0, 0};
    done = false;
    for (int k = 0; k < 6000 && !done; ++k) {
        const Steering x = g.steer(from, ring, s);
        done = x.arrived;
        from = from + DVec3{x.velocity.x, 0.0, x.velocity.z} * (1.0 / 60.0);
    }
    GIANT_CHECK(done && from.x < 39.0);
    double closest = 100.0;
    for (const Neighbour& n : ring) closest = std::min(closest, std::hypot(from.x - n.position.x, from.z - n.position.z));
    GIANT_CHECK(closest > apart - 0.12 && closest < apart + 0.12 && std::hypot(from.x - 40.0, from.z) < 2.0 * apart + 0.12);
}

// GIANT_FOLLOW_SEED: other crowds (the three below are always run).
GIANT_TEST("follow stress: crowds of 2 to 150 sent to one spot from every side gather round it row on row: all arrive, none on another, none far out") {
    std::vector<u32> seeds = {4242, 7, 19};
    if (const std::string more = giant::environment_path("GIANT_FOLLOW_SEED").string(); !more.empty()) {
        seeds = {static_cast<u32>(std::strtoul(more.c_str(), nullptr, 10))};
    }
    double worst_out = 0.0, worst_time = 0.0, steering = 0.0;
    u64 steers = 0;
    u64 crowds = 0, walkers = 0;
    for (const u32 seed : seeds) {
        std::mt19937 rng(seed);
        const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
        for (int trial = 0; trial < 24; ++trial) {
            const usize count = trial < 4 ? static_cast<usize>(2 + trial) : static_cast<usize>(2 + rng() % 149);
            FollowSettings s;
            s.radius = trial % 5 == 4 ? 0.2f + static_cast<float>(unit()) : 0.35f; // (some crowds of bigger or smaller ones)
            s.speed = 1.0f + static_cast<float>(unit()) * 3.0f;
            const DVec3 spot{unit() * 100.0, 0.0, unit() * 100.0};
            struct One {
                PathFollower follow;
                DVec3 at{};
                Vec3 velocity{};
                bool arrived = false;
                double seconds = 0.0, waited = 0.0;
            };
            std::vector<One> all(count);
            // From one side (a column on a road), or from all round.
            const bool column = trial % 2 == 0;
            for (usize k = 0; k < count; ++k) {
                const double angle = column ? 0.02 * (unit() - 0.5) : static_cast<double>(k) * 2.399963;
                // (Each with room where it starts.)
                const double wide = 2.0 * static_cast<double>(s.radius) + 0.2;
                const double away = 8.0 + static_cast<double>(k) * (column ? wide : wide * 0.3);
                all[k].at = spot + DVec3{std::cos(angle) * away, 0.0, std::sin(angle) * away + (column ? (unit() - 0.5) : 0.0)};
                all[k].follow.set_path({all[k].at, spot});
            }
            std::vector<Neighbour> near_ones;
            const double dt = 1.0 / 30.0;
            const double touching = 2.0 * static_cast<double>(s.radius);
            usize arrived = 0;
            double room = 0.0; // of those standing there
            double clock = 0.0;
            for (int step = 0; step < 30 * 600 && arrived < count; ++step) {
                clock += dt;
                for (usize k = 0; k < count; ++k) {
                    One& w = all[k];
                    if (w.arrived) continue;
                    near_ones.clear();
                    // (As the editor gives them: those within reach of its steering, a few dozen at most.)
                    const double reach = touching + static_cast<double>(s.avoid) + 1.0;
                    for (usize o = 0; o < count && near_ones.size() < 48; ++o) {
                        if (o == k || std::hypot(all[o].at.x - w.at.x, all[o].at.z - w.at.z) > reach) continue;
                        near_ones.push_back({all[o].at, all[o].velocity, s.radius, !all[o].arrived && !(length(all[o].velocity) > 0.1f)});
                    }
                    s.gather = static_cast<float>(gather_radius(room, s.radius, s.speed, w.waited));
                    const auto begun = std::chrono::steady_clock::now();
                    const Steering x = w.follow.steer(w.at, near_ones, s);
                    steering += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begun).count();
                    ++steers;
                    if (x.rounding) w.waited += dt;
                    if (x.arrived) {
                        w.arrived = true;
                        w.velocity = {};
                        w.seconds = clock;
                        ++arrived;
                        room += room_of(s.radius);
                        continue;
                    }
                    w.velocity = x.velocity;
                    w.at = w.at + DVec3{x.velocity.x, 0.0, x.velocity.z} * dt;
                }
                // Bodies keep apart (as the physics' capsules do): those overlapping pushed off each other, one standing not moved.
                for (int pass = 0; pass < 2; ++pass) {
                    for (usize a = 0; a < count; ++a) {
                        for (usize b = a + 1; b < count; ++b) {
                            const double dx = all[b].at.x - all[a].at.x, dz = all[b].at.z - all[a].at.z;
                            const double dist = std::hypot(dx, dz);
                            if (dist >= touching || dist < 1e-9 || (all[a].arrived && all[b].arrived)) continue;
                            const double push = touching - dist;
                            const double share_a = all[a].arrived ? 0.0 : (all[b].arrived ? 1.0 : 0.5);
                            all[a].at = all[a].at - DVec3{dx / dist, 0.0, dz / dist} * (push * share_a);
                            all[b].at = all[b].at + DVec3{dx / dist, 0.0, dz / dist} * (push * (1.0 - share_a));
                        }
                    }
                }
            }
            // All there; none on another; the crowd no wider than rows round the spot make it (and a row to spare).
            double out = 0.0, closest = 1e9, slowest = 0.0;
            for (usize a = 0; a < count; ++a) {
                out = std::max(out, std::hypot(all[a].at.x - spot.x, all[a].at.z - spot.z));
                slowest = std::max(slowest, all[a].seconds);
                for (usize b = a + 1; b < count; ++b) closest = std::min(closest, std::hypot(all[b].at.x - all[a].at.x, all[b].at.z - all[a].at.z));
            }
            const double place = touching + static_cast<double>(k_beside);
            // (Rows of six, twelve, eighteen ... round the first: n within row r when n <= 1 + 3 r (r + 1).)
            double rows = 0.0;
            while (1.0 + 3.0 * rows * (rows + 1.0) < static_cast<double>(count)) rows += 1.0;
            const double bound = (rows + 1.5) * place;
            const bool fine = arrived == count && closest > touching - 0.05 && out <= bound;
            if (!fine) {
                std::printf("    seed %u trial %d: %zu of %zu arrived, closest %.2f (touching %.2f), out %.2f (bound %.2f, rows %.0f), %s\n", seed, trial,
                            arrived, count, closest, touching, out, bound, rows, column ? "column" : "all round");
            }
            GIANT_CHECK(fine);
            worst_out = std::max(worst_out, out / bound);
            worst_time = std::max(worst_time, slowest);
            ++crowds;
            walkers += count;
        }
    }
    std::printf("    %llu crowds, %llu walkers: widest %.2f of its bound, slowest to gather %.0f s; %.2f us a steer\n", static_cast<unsigned long long>(crowds),
                static_cast<unsigned long long>(walkers), worst_out, worst_time, steering / static_cast<double>(steers));
}
