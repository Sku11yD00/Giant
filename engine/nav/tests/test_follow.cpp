// Following a path: corners in turn, slowing to stop at the end; two
// walkers meeting in a corridor pass each other, neither stopping.
#include "giant/nav/follow.h"
#include "giant/nav/nav.h"

#include "giant_test.h"

#include "giant/core/text_files.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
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
#ifdef NDEBUG
    std::vector<u32> seeds = {4242, 7, 19};
#else
    std::vector<u32> seeds = {4242}; // (with every access checked it takes 20 times as long)
#endif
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

GIANT_TEST("follow: a crowd's reach grows with those in it and, after a lap of looking, with the wait; odd numbers are taken as none") {
    const double one = std::sqrt(room_of(0.35f));
    GIANT_CHECK(std::fabs(one - (0.7 + static_cast<double>(k_beside))) < 1e-6);
    double before = 0.0;
    for (int others = 1; others < 200; others += 7) {
        const double r = gather_radius(room_of(0.35f) * others, 0.35f, 1.4f, 0.0);
        GIANT_CHECK(r > before && r >= one * std::sqrt(static_cast<double>(others)) * 0.525 && r < one * (std::sqrt(static_cast<double>(others) + 1.0) * 0.525 + 0.7));
        before = r;
    }
    const double room = room_of(0.35f) * 50.0;
    GIANT_CHECK(gather_radius(room, 0.35f, 1.4f, 5.0) == gather_radius(room, 0.35f, 1.4f, 0.0));
    GIANT_CHECK(gather_radius(room, 0.35f, 1.4f, 90.0) > gather_radius(room, 0.35f, 1.4f, 40.0) + 1.0);
    // A reach that is not a number is the usual one: with one on its end, it still finds the place beside it.
    FollowSettings s;
    s.gather = std::numeric_limits<float>::quiet_NaN();
    PathFollower f;
    f.set_path({{0, 0, 0}, {10, 0, 0}});
    const Neighbour at_end{{10.0, 0.0, 0.0}, {}, s.radius};
    GIANT_CHECK(f.steer({9.0, 0, 0}, {&at_end, 1}, s).beside);
    // Never faster than it walks, however it is pushed.
    std::mt19937 rng(5);
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    FollowSettings walk;
    double fastest = 0.0;
    for (int k = 0; k < 200000; ++k) {
        Neighbour n[6];
        const usize count = rng() % 7;
        for (usize i = 0; i < count; ++i) {
            n[i] = {{9.0 + (unit() - 0.5) * 3.0, 0.0, (unit() - 0.5) * 3.0}, {static_cast<float>(unit() - 0.5) * 3.0f, 0.0f, static_cast<float>(unit() - 0.5) * 3.0f}, 0.35f, rng() % 2 == 0};
        }
        fastest = std::max(fastest, static_cast<double>(length(f.steer({unit() * 10.0, 0.0, 0.0}, {n, count}, walk).velocity)));
    }
    GIANT_CHECK(fastest < static_cast<double>(walk.speed) * 1.0001);
}

GIANT_TEST("follow stress: two to ten of any size and pace, and giants, sent to one spot at once all come to rest") {
    u32 seed = 11;
    if (const std::string more = giant::environment_path("GIANT_FOLLOW_SEED").string(); !more.empty()) seed = static_cast<u32>(std::strtoul(more.c_str(), nullptr, 10));
    std::mt19937 rng(seed);
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    int stuck = 0;
    double slowest = 0.0;
    for (int trial = 0; trial < 900; ++trial) {
        const double size = trial % 9 == 0 ? std::pow(10.0, 1.0 + 1.7 * unit()) : 1.0; // (one in nine: giants of 10 to 500 times)
        const usize count = 2 + rng() % 9;
        struct One {
            PathFollower follow;
            FollowSettings s;
            DVec3 at{};
            Vec3 velocity{};
            bool arrived = false;
            double waited = 0.0;
        };
        std::vector<One> all(count);
        for (One& w : all) {
            const double angle = unit() * 6.2831853, away = (2.0 + 6.0 * unit()) * size;
            const float z = static_cast<float>(size);
            w.s.radius = (0.2f + 0.45f * static_cast<float>(unit())) * z;
            w.s.speed = (0.8f + 4.0f * static_cast<float>(unit())) * std::sqrt(z);
            w.s.corner *= z;
            w.s.arrive *= z;
            w.s.slow *= z;
            w.s.avoid *= z;
            w.at = {std::cos(angle) * away, 0.0, std::sin(angle) * away};
            w.follow.set_path({w.at, {0, 0, 0}});
        }
        const double dt = trial % 3 == 0 ? 1.0 / 30.0 : 1.0 / 60.0;
        usize arrived = 0;
        double clock = 0.0, room = 0.0;
        const double most = 60.0 * std::sqrt(size);
        std::vector<Neighbour> others;
        for (; clock < most && arrived < count; clock += dt) {
            for (usize k = 0; k < count; ++k) {
                One& w = all[k];
                if (w.arrived) continue;
                others.clear();
                for (const One& o : all) {
                    if (&o != &w) others.push_back({o.at, o.velocity, o.s.radius, !o.arrived && !(length(o.velocity) > 0.1f)});
                }
                w.s.gather = static_cast<float>(gather_radius(room, w.s.radius, w.s.speed, w.waited));
                const Steering x = w.follow.steer(w.at, others, w.s);
                if (x.rounding) w.waited += dt;
                w.velocity = x.velocity;
                if (x.arrived) {
                    w.arrived = true;
                    ++arrived;
                    room += room_of(w.s.radius);
                } else {
                    w.at = w.at + DVec3{x.velocity.x, 0.0, x.velocity.z} * dt;
                }
            }
            for (usize a = 0; a < count; ++a) {
                for (usize b = a + 1; b < count; ++b) {
                    const double dx = all[b].at.x - all[a].at.x, dz = all[b].at.z - all[a].at.z, dist = std::hypot(dx, dz);
                    const double touching = static_cast<double>(all[a].s.radius + all[b].s.radius);
                    if (dist >= touching || dist < 1e-9 || (all[a].arrived && all[b].arrived)) continue;
                    const double share_a = all[a].arrived ? 0.0 : (all[b].arrived ? 1.0 : 0.5);
                    all[a].at = all[a].at - DVec3{dx / dist, 0.0, dz / dist} * ((touching - dist) * share_a);
                    all[b].at = all[b].at + DVec3{dx / dist, 0.0, dz / dist} * ((touching - dist) * (1.0 - share_a));
                }
            }
        }
        if (arrived < count) {
            ++stuck;
            if (stuck < 6) std::printf("    trial %d: %zu of %zu, size %.0f\n", trial, arrived, count, size);
        }
        slowest = std::max(slowest, clock / std::sqrt(size));
    }
    std::printf("    900 small crowds: %d with someone still walking, the slowest %.0f s\n", stuck, slowest);
    GIANT_CHECK(stuck == 0);
}

GIANT_TEST("follow: ground that drops away is known from a kerb or a wall; places beside others are not taken off it") {
    NavMap map;
    // Ground 3 m up for x under 20, 0 from there on (a ledge); a kerb of 20 cm at x 10.
    NavTile tile;
    tile.cell = {0, 0};
    tile.height.assign(k_nav_side * k_nav_side, 0.0f);
    tile.walkable.assign(k_nav_side * k_nav_side, 1);
    for (u32 j = 0; j < k_nav_side; ++j) {
        for (u32 i = 0; i < 40; ++i) tile.height[j * k_nav_side + i] = i < 20 ? 3.2f : 3.0f;
        tile.walkable[j * k_nav_side + 60] = 0; // (a thin wall at x 30, a lake from 50 on)
        for (u32 i = 100; i < k_nav_side; ++i) tile.walkable[j * k_nav_side + i] = 2;
    }
    map.set_tile(std::move(tile));
    GIANT_CHECK(!drops_away(map, {5, 3.2, 5}, {19, 3, 9}));   // over the kerb, down it
    GIANT_CHECK(!drops_away(map, {19, 3, 9}, {5, 3.2, 5}));   // and up
    GIANT_CHECK(drops_away(map, {15, 3, 5}, {21, 0, 5}));     // off the ledge
    GIANT_CHECK(!drops_away(map, {21, 0, 5}, {15, 3, 5}));    // up against it
    GIANT_CHECK(!drops_away(map, {25, 0, 5}, {35, 0, 5}));    // a wall is no drop
    GIANT_CHECK(drops_away(map, {45, 0, 5}, {55, 0, 5}));     // into the lake
    GIANT_CHECK(!drops_away(map, {55, 0, 5}, {45, 0, 5}));    // out of it
    GIANT_CHECK(!drops_away(map, {-5, 0, 5}, {5, 3.2, 5}));   // from a tile not built
    GIANT_CHECK(!drops_away(map, {5, 0, 5}, {5, 0, 5}));
    GIANT_CHECK(drops_away(map, {5, 0, 5}, {std::numeric_limits<double>::quiet_NaN(), 0, 5}));
    const MapGround ground(map);
    // Sent to a spot 60 cm from the ledge, one standing on it, coming along the edge from each side: the
    // place taken is never over it.
    FollowSettings s;
    const Neighbour on{{19.4, 3.0, 20.0}, {}, s.radius};
    for (int k = 0; k < 24; ++k) {
        PathFollower f;
        const double a = 3.14159265 * (0.5 + static_cast<double>(k) / 23.0);
        DVec3 at{19.4 + 5.0 * std::cos(a), 3.0, 20.0 + 5.0 * std::sin(a)};
        f.set_path({at, {19.4, 3.0, 20.0}});
        bool arrived = false;
        double furthest = 0.0;
        for (int step = 0; step < 3000 && !arrived; ++step) {
            const Steering x = f.steer(at, {&on, 1}, s, &ground);
            arrived = x.arrived;
            at = at + DVec3{x.velocity.x, 0.0, x.velocity.z} * (1.0 / 60.0);
            furthest = std::max(furthest, at.x);
        }
        GIANT_CHECK(arrived && furthest < 20.0);
    }
}

GIANT_TEST("follow: shoved back out of the door with others on its end behind the wall, it goes in by its line, not to a place beside them on its own side") {
    // A wall along x with a door at x 23 to 25; its end right behind the wall, others standing round it.
    world::Terrain t;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) t.set({cx, cz}, world::Terrain::Heights(usize{t.samples()} * t.samples(), 0.0f));
    }
    const auto wall = [](double x0, double x1) {
        Obstacle o;
        o.center = {(x0 + x1) * 0.5, 1.5, 20.25};
        o.half = {static_cast<float>((x1 - x0) * 0.5), 1.5f, 0.1f};
        return o;
    };
    const Obstacle walls[] = {wall(0.0, 23.0), wall(25.0, 40.0)};
    NavMap map;
    map.set_tile(build_tile({0, 0}, t, walls, map.settings()));
    const MapGround ground(map);
    FollowSettings s;
    for (const int crowd : {1, 3, 7}) {
        std::vector<Neighbour> standing;
        const DVec3 end{21.25, 0.0, 21.0};
        for (int k = 0; k < crowd; ++k) standing.push_back({{end.x + 0.65 * (k % 3), 0.0, end.z + 0.65 * (k / 3)}, {}, 0.3f});
        for (const double x : {22.5, 22.9, 23.3, 23.7}) {
            PathFollower f;
            f.set_path({{24.25, 0.0, 21.0}, end});
            DVec3 at{x, 0.0, 19.4};
            Steering st;
            for (int k = 0; k < 60 * 30 && !st.arrived; ++k) {
                if (k % 240 == 239 && st.rounding) f.turn_round(); // (as who walks it does, that side leading nowhere)
                st = f.steer(at, standing, s, &ground);
                // (Along the wall where it meets it.)
                for (const DVec3 by : {DVec3{static_cast<double>(st.velocity.x) / 60.0, 0.0, 0.0}, DVec3{0.0, 0.0, static_cast<double>(st.velocity.z) / 60.0}}) {
                    if (!walled(map, at, at + by)) at = at + by;
                }
            }
            if (!(st.arrived && at.z > 20.4)) std::printf("    %d standing there, from x %.2f: %s at %.2f %.2f\n", crowd, x, st.arrived ? "arrived" : "still going", at.x, at.z);
            GIANT_CHECK(st.arrived && at.z > 20.4 && std::hypot(at.x - end.x, at.z - end.z) < 2.5);
        }
    }
}

GIANT_TEST("follow: the corner in a doorway is not cut into its jamb") {
    // A wall along x with a door one sample wide at x 20 to 20.5, and the way on inside turning hard aside.
    world::Terrain t;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) t.set({cx, cz}, world::Terrain::Heights(usize{t.samples()} * t.samples(), 0.0f));
    }
    const auto wall = [](double x0, double x1) {
        Obstacle o;
        o.center = {(x0 + x1) * 0.5, 1.5, 20.25};
        o.half = {static_cast<float>((x1 - x0) * 0.5), 1.5f, 0.1f};
        return o;
    };
    const Obstacle walls[] = {wall(0.0, 19.75), wall(20.75, 40.0)};
    NavMap map;
    map.set_tile(build_tile({0, 0}, t, walls, map.settings()));
    GIANT_CHECK(walled(map, {20.25, 0.0, 19.0}, {17.0, 0.0, 21.5}) && !walled(map, {20.25, 0.0, 19.0}, {20.25, 0.0, 21.5}));
    GIANT_CHECK(!walled(map, {20.25, 0.0, 19.0}, {-20.0, 0.0, 19.0})); // (off to a tile not built)
    PathFollower caught; // (beside its first corner, sent up to that)
    caught.set_path({{5.0, 0.0, 5.0}, {5.0, 0.0, 9.0}}, true);
    GIANT_CHECK(caught.corner() == 0 && caught.steer({4.7, 0.0, 5.0}, {}, {}).velocity.x > 1.0f);
    GIANT_CHECK(caught.steer({4.9, 0.0, 5.0}, {}, {}).velocity.x > 1.0f && caught.corner() == 0); // (caught yet, perhaps)
    GIANT_CHECK(caught.steer({4.97, 0.0, 5.0}, {}, {}).velocity.z > 1.0f && caught.corner() == 1);
    const MapGround ground(map);
    for (const double aside : {-6.0, -2.0, 2.0, 6.0}) {
        for (const float corner : {0.6f, 1.2f}) {
            PathFollower f;
            FollowSettings settings;
            settings.corner = corner;
            DVec3 at{20.25 + aside * 0.4, 0.0, 16.25};
            PathSearch s(map, at, {20.25 + aside, 0.0, 21.25});
            while (s.state() == SearchState::searching) s.advance(4096);
            GIANT_CHECK(s.state() == SearchState::found);
            f.set_path(s.path());
            bool arrived = false;
            double nearest = 1.0;
            for (int k = 0; k < 1200 && !arrived; ++k) {
                const Steering x = f.steer(at, {}, settings, &ground);
                arrived = x.arrived;
                at = at + DVec3{x.velocity.x, 0.0, x.velocity.z} * (1.0 / 60.0);
                const double off = std::max(std::fabs(at.z - 20.25) - 0.1, 0.0);
                nearest = std::min(nearest, std::hypot(off, std::max(0.5 - std::fabs(at.x - 20.25), 0.0)));
            }
            GIANT_CHECK(arrived && nearest > 0.15);
        }
    }
}
