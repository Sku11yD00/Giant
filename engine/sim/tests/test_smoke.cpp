// Smoke in rooms: kept in by walls, up to the ceiling, out of a door or a new hole, off with the wind.
#include "giant/core/jobs.h"
#include "giant/sim/physics.h"
#include "giant/sim/smoke.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::sim;

namespace {

BodyId box(PhysicsWorld& w, const DVec3& at, const Vec3& half) {
    BodyDesc d;
    d.position = at;
    Part p;
    p.shape = BoxShape{half};
    d.parts.push_back(p);
    return w.add(d);
}

// Two rooms 6 x 3 x 6 m inside, side by side along x with a wall between at x = 3.1; the ground under them.
struct House {
    JobSystem jobs{1};
    PhysicsWorld world{jobs};
    BodyId between = 0, east = 0;
    House() {
        box(world, {0.0, -0.5, 0.0}, {100.0f, 0.5f, 100.0f});
        box(world, {3.1, 3.1, 0.0}, {6.3f, 0.1f, 3.3f}); // the roof over both
        box(world, {-3.1, 1.5, 0.0}, {0.1f, 1.5f, 3.2f});
        between = box(world, {3.1, 1.5, 0.0}, {0.1f, 1.5f, 3.2f});
        east = box(world, {9.3, 1.5, 0.0}, {0.1f, 1.5f, 3.2f});
        box(world, {3.1, 1.5, 3.1}, {6.3f, 1.5f, 0.1f});
        box(world, {3.1, 1.5, -3.1}, {6.3f, 1.5f, 0.1f});
    }
};

struct Where {
    float west = 0.0f, east = 0.0f, out = 0.0f; // cubic metres in each
};
Where where(const Smoke& s) {
    Where w;
    for (const Smoke::Cell& c : s.cells()) {
        const float v = c.density * c.size * c.size * c.size;
        const bool in = c.at.y < 3.1 && std::fabs(c.at.z) < 3.1;
        (in && c.at.x > -3.1 && c.at.x < 3.1 ? w.west : in && c.at.x >= 3.1 && c.at.x < 9.3 ? w.east : w.out) += v;
    }
    return w;
}
void go(Smoke& s, const PhysicsWorld& w, double seconds, Vec3 wind = {}, double frame = 1.0 / 60.0) {
    const int n = static_cast<int>(std::lround(seconds / frame));
    for (int i = 0; i < n; ++i) s.update(frame, w, wind);
}

} // namespace

GIANT_TEST("smoke: a blast's fills its room and stays in it; a hole knocked in the wall lets it through, then outside") {
    House h;
    Smoke s;
    GIANT_CHECK(s.add({.at = {0.0, 1.0, 0.0}, .volume = 60.0f, .fades = 1.0e6f}) != 0);
    go(s, h.world, 4.0);
    Where w = where(s);
    std::printf("  4 s: %.1f m3 in its room, %.2f in the next, %.2f out; %u cells\n", static_cast<double>(w.west), static_cast<double>(w.east), static_cast<double>(w.out), s.stats().cells);
    GIANT_CHECK(w.west > 58.0f && w.west < 60.5f && w.east == 0.0f && w.out == 0.0f);
    // In every corner of it.
    for (const double x : {-2.6, 2.6}) {
        for (const double z : {-2.6, 2.6}) GIANT_CHECK(s.density({x, 2.6, z}) > 0.3f && s.density({x, 0.4, z}) > 0.1f);
    }
    // The wall between goes: through it in a moment, without a word of where.
    h.world.remove(h.between);
    s.changed({3.1, 1.5, 0.0}, 3.0);
    go(s, h.world, 6.0);
    w = where(s);
    std::printf("  6 s after the wall went: %.1f and %.1f, %.2f out\n", static_cast<double>(w.west), static_cast<double>(w.east), static_cast<double>(w.out));
    GIANT_CHECK(w.east > 0.4f * w.west && w.out == 0.0f);
    {
        // (Told of it, half a second is enough; not told, it is found later.)
        const auto soon = [](bool told) {
            House other;
            Smoke t;
            (void)t.add({.at = {2.0, 1.5, 0.0}, .volume = 60.0f, .fades = 1.0e6f});
            go(t, other.world, 4.0);
            other.world.remove(other.between);
            if (told) t.changed({3.1, 1.5, 0.0}, 3.0);
            go(t, other.world, 0.5);
            return where(t).east;
        };
        const float told = soon(true), untold = soon(false);
        std::printf("  half a second after: told %.2f, not told %.2f\n", static_cast<double>(told), static_cast<double>(untold));
        GIANT_CHECK(told > 1.5f * untold && told > 0.5f);
    }
    // The outer wall too, and nobody said: found by itself soon enough.
    h.world.remove(h.east);
    go(s, h.world, 15.0);
    GIANT_CHECK(where(s).out > 5.0f);
    s.clear();
    GIANT_CHECK(s.cells().empty() && s.stats().clouds == 0 && s.stats().cells == 0);
}

GIANT_TEST("smoke: hot smoke gathers under the ceiling, cold lies even; outside it goes with the wind and thins") {
    House h;
    const auto high = [&h](float rise) {
        Smoke s;
        (void)s.add({.at = {0.0, 0.5, 0.0}, .volume = 25.0f, .rise = rise, .fades = 1.0e6f});
        go(s, h.world, 8.0);
        float up = 0.0f, low = 0.0f;
        for (const Smoke::Cell& c : s.cells()) (c.at.y > 1.5 ? up : low) += c.density;
        return up / std::max(low, 1.0e-3f);
    };
    const float hot = high(1.0f), cold = high(0.0f);
    std::printf("  over by under half way up: hot %.2f, cold %.2f\n", static_cast<double>(hot), static_cast<double>(cold));
    GIANT_CHECK(hot > 1.4f && cold < 1.2f);
    Smoke s;
    (void)s.add({.at = {40.0, 1.0, 0.0}, .volume = 60.0f});
    go(s, h.world, 1.0, {5.0f, 0.0f, 0.0f});
    const float was = s.stats().amount;
    go(s, h.world, 6.0, {5.0f, 0.0f, 0.0f});
    double x = 0.0, all = 0.0;
    for (const Smoke::Cell& c : s.cells()) {
        x += c.at.x * static_cast<double>(c.density);
        all += static_cast<double>(c.density);
    }
    std::printf("  outside in 5 m/s: %.1f m along, %.0f of %.0f m3 left\n", x / all - 40.0, static_cast<double>(s.stats().amount), static_cast<double>(was));
    GIANT_CHECK(x / all > 60.0 && s.stats().amount < 0.6f * was);
    {
        // Nothing of it is lost but what fades, blown about or lying still.
        Smoke t;
        (void)t.add({.at = {40.0, 1.0, 0.0}, .volume = 60.0f, .fades = 1.0e9f});
        go(t, h.world, 16.0, {5.0f, 0.0f, 0.0f});
        std::printf("  not fading, 16 s in the wind: %.1f of 60 m3\n", static_cast<double>(t.stats().amount));
        GIANT_CHECK(std::fabs(t.stats().amount - 60.0f) < 1.5f);
        // (Out in the open it fades four times as fast as under a roof.)
        const auto left = [&h](const DVec3& at) {
            Smoke u;
            (void)u.add({.at = at, .volume = 30.0f, .fades = 20.0f});
            go(u, h.world, 5.0);
            return u.stats().amount;
        };
        const float under = left({0.0, 1.0, 0.0}), open = left({40.0, 1.0, 0.0});
        GIANT_CHECK(under > 21.0f && under < 25.0f && open > 9.0f && open < 14.0f);
    }
    go(s, h.world, 60.0, {5.0f, 0.0f, 0.0f});
    GIANT_CHECK(s.stats().clouds == 0 && s.cells().empty()); // (gone, and nothing kept)
}

GIANT_TEST("smoke: a fire's comes as long as it burns; the same at any frame rate; what one sees through it") {
    House h;
    const auto burn = [&h](double frame) {
        Smoke s;
        const SmokeId id = s.add({.at = {0.0, 0.5, 0.0}, .volume = 20.0f, .seconds = 5.0f, .fades = 1.0e6f});
        go(s, h.world, 2.5, {}, frame);
        const float half = s.stats().amount;
        GIANT_CHECK(half > 8.0f && half < 12.0f);
        GIANT_CHECK(s.feed(id, {1.0, 0.5, 0.0}, 10.0f, 1.0f) && !s.feed(id + 9, {}, 1.0f, 1.0f));
        go(s, h.world, 2.5, {}, frame);
        return std::vector<Smoke::Cell>(s.cells().begin(), s.cells().end());
    };
    const std::vector<Smoke::Cell> a = burn(1.0 / 60.0), b = burn(1.0 / 20.0);
    GIANT_CHECK(a.size() == b.size() && !a.empty());
    for (usize i = 0; i < std::min(a.size(), b.size()); ++i) GIANT_CHECK(a[i].at == b[i].at && a[i].density == b[i].density);
    Smoke s;
    (void)s.add({.at = {0.0, 1.0, 0.0}, .volume = 80.0f, .fades = 1.0e6f});
    go(s, h.world, 4.0);
    const float through = s.between({-3.0, 1.5, 0.0}, {3.0, 1.5, 0.0});
    std::printf("  6 m of it: %.2f\n", static_cast<double>(through));
    GIANT_CHECK(through > 3.0f && through <= 6.1f);
    GIANT_CHECK(s.between({4.0, 1.5, 0.0}, {9.0, 1.5, 0.0}) == 0.0f && s.between({0.0, 1.5, 0.0}, {0.0, 1.5, 0.0}) == 0.0f);
    GIANT_CHECK(std::isfinite(s.between({1.0e17, 1.0, 0.0}, {-1.0e17, 1.0, 0.0})));
    // A little of it, slowly: kept till there is enough to see.
    Smoke slow;
    (void)slow.add({.at = {0.0, 1.0, 0.0}, .volume = 1.0f, .seconds = 60.0f, .fades = 1.0e9f});
    go(slow, h.world, 61.0);
    std::printf("  1 m3 over a minute: %.2f\n", static_cast<double>(slow.stats().amount));
    GIANT_CHECK(slow.stats().amount > 0.9f && slow.stats().amount < 1.02f);
    // Things breaking by it all the while do not hold it back.
    Smoke broken, calm;
    for (Smoke* one : {&broken, &calm}) (void)one->add({.at = {40.0, 1.0, 0.0}, .volume = 400.0f, .cell = 0.5f, .fades = 1.0e6f});
    for (int i = 0; i < 180; ++i) {
        broken.changed({40.0, 1.0, 0.0}, 20.0);
        broken.update(1.0 / 60.0, h.world, {});
        calm.update(1.0 / 60.0, h.world, {});
    }
    const auto fills = [](const Smoke& one) { // cubic metres
        float v = 0.0f;
        for (const Smoke::Cell& c : one.cells()) v += c.size * c.size * c.size;
        return v;
    };
    std::printf("  400 m3 in 3 s: over %.0f m3, with all of it breaking round it %.0f\n", static_cast<double>(fills(calm)), static_cast<double>(fills(broken)));
    GIANT_CHECK(fills(broken) > 0.5f * fills(calm));
    GIANT_CHECK(std::fabs(s.between({-50.0, 1.5, 0.0}, {50.0, 1.5, 0.0}) - through) < 0.7f);
}

GIANT_TEST("smoke: a big cloud in the wind hides what is behind it all the while, also as its cells grow") {
    House h;
    Smoke s;
    GIANT_CHECK(s.add({.at = {40.0, 1.0, 40.0}, .volume = 6000.0f}) != 0);
    int through = 0, looked = 0;
    float cell = 0.0f;
    bool grew = false;
    for (int i = 0; i < 900; ++i) {
        s.update(1.0 / 60.0, h.world, {12.0f, 0.0f, 0.0f});
        const auto cells = s.cells();
        if (cells.empty()) continue;
        grew = grew || (cell > 0.0f && cells.front().size > cell);
        cell = cells.front().size;
        for (usize k = 0; k < cells.size(); k += cells.size() / 4 + 1) {
            if (cells[k].density < 0.1f) continue;
            ++looked;
            through += s.between(cells[k].at + DVec3{0.0, 0.0, -100.0}, cells[k].at + DVec3{0.0, 0.0, 100.0}) > 0.0f ? 0 : 1;
        }
    }
    std::printf("  %d lines through it, %d saw nothing; its cells %.2f m in the end\n", looked, through, static_cast<double>(cell));
    GIANT_CHECK(grew && looked > 500 && through == 0);
}

GIANT_TEST("smoke: bad numbers do nothing; many and huge ones stay within their cells and rays, and what they cost") {
    House h;
    Smoke s;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    GIANT_CHECK(s.add({.at = {nan, 0.0, 0.0}}) == 0 && s.add({.volume = 0.0f}) == 0 && s.add({.volume = -1.0f}) == 0 && s.add({.cell = -1.0f}) == 0 &&
                s.add({.seconds = -1.0f}) == 0 && s.add({.fades = 0.0f}) == 0);
    s.update(nan, h.world, {});
    s.update(-1.0, h.world, {});
    s.changed({nan, 0.0, 0.0}, 1.0);
    GIANT_CHECK(s.density({nan, 0.0, 0.0}) == 0.0f && s.stats().clouds == 0);
    GIANT_CHECK(s.add({.volume = std::numeric_limits<float>::max(), .cell = 0.1f}) == 0);
    if (const SmokeId id = s.add({.volume = 30.0f, .seconds = 1.0e-39f}); id != 0) { // (at once)
        go(s, h.world, 1.0);
        for (const Smoke::Cell& c : s.cells()) GIANT_CHECK(std::isfinite(c.density));
        s.clear();
    }
    // 60 at once, one of a cubic kilometre: the most there may be, and none over.
    for (int i = 0; i < 60; ++i) GIANT_CHECK(s.add({.at = {-40.0 + 12.0 * (i % 8), 1.0, 20.0 + 9.0 * (i / 8)}, .volume = i == 30 ? 1.0e9f : 150.0f}) != 0);
    double worst = 0.0, sum = 0.0;
    for (int i = 0; i < 600; ++i) {
        const auto t = std::chrono::steady_clock::now();
        s.update(1.0 / 60.0, h.world, {3.0f, 0.0f, 1.0f});
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        worst = std::max(worst, ms);
        sum += ms;
        GIANT_CHECK(s.stats().clouds <= 32 && s.stats().cells <= 16384 && s.stats().rays <= 1024 + 8);
        if (i % 50 == 0) {
            for (const Smoke::Cell& c : s.cells()) GIANT_CHECK(std::isfinite(c.density) && c.density >= 0.0f);
        }
    }
    std::printf("  32 clouds, %u cells: a frame %.2f ms, %.2f at worst\n", s.stats().cells, sum / 600.0, worst);
#ifdef NDEBUG
    GIANT_CHECK(sum / 600.0 < 4.0);
#endif // (a debug build with sanitizers on a shared runner: ten times slower and more, by its mood)
    // One more is there, whatever there is already; and a frame a second long costs no more than a few.
    const float before = s.stats().amount;
    GIANT_CHECK(s.add({.at = {0.0, 1.0, 0.0}, .volume = 100.0f, .fades = 1.0e6f}) != 0);
    s.update(1.0, h.world, {});
    s.update(0.1, h.world, {});
    s.update(0.1, h.world, {});
    GIANT_CHECK(s.density({0.0, 1.0, 0.0}) > 0.3f && std::isfinite(before));
}
