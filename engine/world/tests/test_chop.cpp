// The sea's chop (world/chop.h): the transform it is built with, and the
// surface it makes under a wind.
#include "giant/world/chop.h"

#include "giant_test.h"

#include <cmath>
#include <numbers>

using namespace giant;
using namespace giant::world;

namespace {

double deviation(const ChopField& f, u32 channel, const std::vector<float>& of) {
    double sum = 0.0;
    double squares = 0.0;
    const usize count = of.size() / 4;
    for (usize i = 0; i < count; ++i) {
        sum += of[i * 4 + channel];
        squares += static_cast<double>(of[i * 4 + channel]) * of[i * 4 + channel];
    }
    (void)f;
    const double mean = sum / static_cast<double>(count);
    return std::sqrt(std::max(squares / static_cast<double>(count) - mean * mean, 0.0));
}

} // namespace

GIANT_TEST("chop: the transform is the inverse Fourier sum") {
    const u32 n = 8;
    std::vector<std::complex<float>> in(n * n);
    for (u32 i = 0; i < n * n; ++i) in[i] = {std::sin(0.7f * static_cast<float>(i)) + 0.2f, std::cos(1.3f * static_cast<float>(i)) * 0.5f};
    std::vector<std::complex<float>> out = in;
    chop_transform(out, n);
    double worst = 0.0;
    for (u32 z = 0; z < n; ++z) {
        for (u32 x = 0; x < n; ++x) {
            std::complex<double> sum{};
            for (u32 j = 0; j < n; ++j) {
                for (u32 i = 0; i < n; ++i) {
                    const double a = 2.0 * std::numbers::pi * (i * x + j * z) / n;
                    sum += std::complex<double>(in[j * n + i]) * std::complex<double>(std::cos(a), std::sin(a));
                }
            }
            worst = std::max(worst, std::abs(sum - std::complex<double>(out[z * n + x])));
        }
    }
    GIANT_CHECK(worst < 1e-3);
    // Not a power of two, or too little room: left alone.
    std::vector<std::complex<float>> odd(36, {1.0f, 0.0f});
    chop_transform(odd, 6);
    GIANT_CHECK(odd[5] == std::complex<float>(1.0f, 0.0f));
    std::vector<std::complex<float>> small(8, {1.0f, 0.0f});
    chop_transform(small, 4);
    GIANT_CHECK(small[3] == std::complex<float>(1.0f, 0.0f));
}

GIANT_TEST("chop: a calm is flat, a wind raises waves, a stronger wind higher ones") {
    Chop calm;
    calm.update({0.0f, 0.0f, 0.0f}, 5.0);
    GIANT_CHECK(calm.roughness() == 0.0f);
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        GIANT_CHECK(deviation(calm.field(c), 1, calm.field(c).move) == 0.0);
    }
    Chop light;
    light.update({2.0f, 0.0f, 0.0f}, 5.0);
    Chop fresh;
    fresh.update({9.0f, 0.0f, 0.0f}, 5.0);
    // A light breeze: a few centimetres; a fresh one: the first cascade's band filled, under a quarter metre
    // (the long waves are the swell's).
    GIANT_CHECK(light.roughness() > 0.005f && light.roughness() < 0.05f);
    GIANT_CHECK(fresh.roughness() > 0.08f && fresh.roughness() < 0.25f);
    // What was made is as rough as the spectrum says (the fields summed: independent, so their squares add).
    double squares = 0.0;
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        const double d = deviation(fresh.field(c), 1, fresh.field(c).move);
        GIANT_CHECK(d > 0.0);
        squares += d * d;
    }
    GIANT_CHECK(std::fabs(std::sqrt(squares) - fresh.roughness()) < 0.25 * fresh.roughness());
    // Every number is one.
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        for (const float v : fresh.field(c).move) GIANT_CHECK(std::isfinite(v));
        for (const float v : fresh.field(c).lean) GIANT_CHECK(std::isfinite(v));
    }
    // A bad wind or time: as it was.
    const u64 version = fresh.version();
    fresh.update({9.0f, 0.0f, 0.0f}, 5.0); // (the same seconds again: nothing made)
    GIANT_CHECK(fresh.version() == version);
    fresh.update({std::nanf(""), 0.0f, 0.0f}, 6.0);
    fresh.update({1.0f, 0.0f, 0.0f}, std::nan(""));
    GIANT_CHECK(fresh.version() == version);
}

GIANT_TEST("chop: the same wind and time give the same sea; it moves, without a jump, and runs with the wind") {
    Chop a;
    Chop b;
    a.update({6.0f, 0.0f, 3.0f}, 100.0);
    b.update({6.0f, 0.0f, 3.0f}, 100.0);
    GIANT_CHECK(a.field(0).move == b.field(0).move && a.field(2).lean == b.field(2).lean);
    // A sixtieth of a second on: nearly where it was (a wave of the shortest band moves millimetres), not the same.
    const std::vector<float> before = a.field(2).move;
    a.update({6.0f, 0.0f, 3.0f}, 100.0 + 1.0 / 60.0);
    double moved = 0.0;
    for (usize i = 0; i < before.size(); i += 4) moved = std::max(moved, std::fabs(static_cast<double>(before[i + 1]) - a.field(2).move[i + 1]));
    GIANT_CHECK(moved > 0.0 && moved < 0.01);
    // The wind turning hard about: the sea follows over seconds, not at once.
    const std::vector<float> first = a.field(0).move;
    a.update({-6.0f, 0.0f, -3.0f}, 100.0 + 2.0 / 60.0);
    double jump = 0.0;
    for (usize i = 0; i < first.size(); i += 4) jump = std::max(jump, std::fabs(static_cast<double>(first[i + 1]) - a.field(0).move[i + 1]));
    GIANT_CHECK(jump < 0.05);
    GIANT_CHECK(a.wind().x > 5.0f);
    // With the wind along +x the surface leans more along x than across.
    Chop east;
    east.update({8.0f, 0.0f, 0.0f}, 3.0);
    GIANT_CHECK(deviation(east.field(0), 0, east.field(0).lean) > 1.3 * deviation(east.field(0), 1, east.field(0).lean));
    // And its waves run downwind: a little later the pattern is best matched a little way along +x.
    const u32 n = k_chop_size;
    const std::vector<float> then = east.field(0).move;
    east.update({8.0f, 0.0f, 0.0f}, 3.25);
    const auto match = [&](int shift) {
        double sum = 0.0;
        for (u32 j = 0; j < n; ++j) {
            for (u32 i = 0; i < n; ++i) {
                const u32 from = (i + n - static_cast<u32>(shift + static_cast<int>(n))) % n;
                sum += static_cast<double>(then[(j * n + (from % n)) * 4 + 1]) * east.field(0).move[(j * n + i) * 4 + 1];
            }
        }
        return sum;
    };
    GIANT_CHECK(match(2) > match(0) && match(2) > match(-2));
}

GIANT_TEST("chop: crests are pinched and troughs spread; the fold's numbers are the moves' slopes; heights are read between samples") {
    Chop sea;
    sea.update({10.0f, 0.0f, 0.0f}, 12.0);
    const ChopField& f = sea.field(0);
    const u32 n = k_chop_size;
    // Where the water stands high it is drawn together (the moves' spread under 0), where low apart.
    double high = 0.0;
    double low = 0.0;
    u32 highs = 0;
    u32 lows = 0;
    const double d = deviation(f, 1, f.move);
    for (usize i = 0; i < static_cast<usize>(n) * n; ++i) {
        const double spread = static_cast<double>(f.lean[i * 4 + 2]);
        if (f.move[i * 4 + 1] > d) {
            high += spread;
            ++highs;
        } else if (f.move[i * 4 + 1] < -d) {
            low += spread;
            ++lows;
        }
    }
    GIANT_CHECK(highs > 0 && lows > 0);
    GIANT_CHECK(high / highs < -0.02 && low / lows > 0.02);
    // lean's third number is x's move's slope along x.
    const usize at = 40 * n + 50;
    const float per = static_cast<float>(n) / (2.0f * f.tile);
    GIANT_CHECK(std::fabs(f.lean[at * 4 + 2] - ((f.move[(at + 1) * 4] - f.move[(at - 1) * 4]) +
                                                (f.move[(at + n) * 4 + 2] - f.move[(at - n) * 4 + 2])) * per) < 1e-5f);
    // The height at a sample's place is the three cascades' read there, each between its own samples; halfway
    // to the next sample of the finest, the mean of the two; a tile of each on (their product), the same again.
    const auto read = [&](u32 c, double x, double z) {
        const ChopField& g = sea.field(c);
        const double u = (x / g.tile - std::floor(x / g.tile)) * n;
        const double v = (z / g.tile - std::floor(z / g.tile)) * n;
        const u32 i0 = static_cast<u32>(u) % n, j0 = static_cast<u32>(v) % n, i1 = (i0 + 1) % n, j1 = (j0 + 1) % n;
        const double fu = u - std::floor(u), fv = v - std::floor(v);
        const auto h = [&](u32 i, u32 j) { return static_cast<double>(g.move[(static_cast<usize>(j) * n + i) * 4 + 1]); };
        return (h(i0, j0) * (1 - fu) + h(i1, j0) * fu) * (1 - fv) + (h(i0, j1) * (1 - fu) + h(i1, j1) * fu) * fv;
    };
    const double x = 50.0 * f.tile / n + 0.013;
    const double z = 40.0 * f.tile / n + 0.007;
    GIANT_CHECK(std::fabs(sea.height(x, z) - (read(0, x, z) + read(1, x, z) + read(2, x, z))) < 1e-4);
    GIANT_CHECK(std::fabs(sea.height(-x, -z) - (read(0, -x, -z) + read(1, -x, -z) + read(2, -x, -z))) < 1e-4);
    const ChopField& fine = sea.field(2);
    const double step = static_cast<double>(fine.tile) / n;
    const float here = fine.move[(7 * n + 9) * 4 + 1], next = fine.move[(7 * n + 10) * 4 + 1];
    GIANT_CHECK(std::fabs(read(2, 9.5 * step, 7.0 * step) - 0.5 * (here + next)) < 1e-4);
    GIANT_CHECK(std::fabs(read(2, 9.0 * step - fine.tile, 7.0 * step) - here) < 1e-4);
    GIANT_CHECK(sea.roughness() > 0.0f);
    GIANT_CHECK(std::isfinite(sea.height(-1234567.25, 7654321.5)));
    GIANT_CHECK(sea.height(std::nan(""), 0.0) == 0.0f);
}

GIANT_TEST("chop: made on other threads it is the same sea") {
    JobSystem jobs(2);
    Chop here;
    Chop there;
    for (int step = 0; step < 4; ++step) {
        const double seconds = 20.0 + step * 0.1;
        here.update({7.0f, 0.0f, -2.0f}, seconds);
        there.begin({7.0f, 0.0f, -2.0f}, seconds, jobs);
        there.finish(jobs);
    }
    GIANT_CHECK(here.version() == there.version());
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        GIANT_CHECK(here.field(c).move == there.field(c).move && here.field(c).lean == there.field(c).lean);
    }
    // The same seconds again: nothing begun, finish comes straight back.
    const u64 version = there.version();
    there.begin({7.0f, 0.0f, -2.0f}, 20.3, jobs);
    there.finish(jobs);
    GIANT_CHECK(there.version() == version);
}

GIANT_TEST("chop: foam is laid where waves fold, more in a gale, and fades where it was left") {
    const auto lying = [](const Chop& c, u32 cascade) {
        double sum = 0.0;
        const ChopField& f = c.field(cascade);
        for (usize i = 3; i < f.move.size(); i += 4) {
            GIANT_CHECK(f.move[i] >= 0.0f && f.move[i] <= 1.0f);
            sum += f.move[i];
        }
        return sum / static_cast<double>(f.move.size() / 4);
    };
    Chop breeze, fresh, gale;
    for (u32 i = 0; i < 40; ++i) {
        const double seconds = 100.0 + i / 10.0;
        breeze.update({3.0f, 0.0f, 0.0f}, seconds);
        fresh.update({9.0f, 0.0f, 0.0f}, seconds);
        gale.update({20.0f, 0.0f, 0.0f}, seconds);
    }
    // A breeze leaves the sea dark; a fresh wind whitens a little of it and a gale a good deal more, never most.
    GIANT_CHECK(lying(breeze, 0) < 0.002);
    GIANT_CHECK(lying(fresh, 0) > 0.001 && lying(fresh, 0) < 0.08);
    GIANT_CHECK(lying(gale, 0) > 2.0 * lying(fresh, 0) && lying(gale, 0) < 0.4);
    // Ripples lay none.
    GIANT_CHECK(lying(gale, 2) == 0.0);
    // Each cascade's steepness is told in every sample, and there is some once the wind blows.
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        GIANT_CHECK(gale.steepness(c) > 0.02f && gale.steepness(c) < 0.5f);
        GIANT_CHECK(gale.field(c).lean[3] == gale.steepness(c) && gale.field(c).lean[4 * 777 + 3] == gale.steepness(c));
    }
    // Foam outlasts the fold that laid it: a moment on most of it still lies; a minute on, with the wind
    // dropped to a breeze, it is gone.
    const double had = lying(gale, 0);
    const std::vector<float> was = gale.field(0).move;
    gale.update({20.0f, 0.0f, 0.0f}, 104.0 + 1.0 / 30.0);
    usize kept = 0, laid = 0;
    for (usize i = 3; i < was.size(); i += 4) {
        if (was[i] > 0.5f) {
            ++laid;
            kept += gale.field(0).move[i] > 0.4f ? 1u : 0u;
        }
    }
    GIANT_CHECK(laid > 0 && kept == laid);
    GIANT_CHECK(gale.foam() > 0.9f && breeze.foam() < gale.foam());
    // A clock run backwards fades it as one run forwards does (it never piles up).
    {
        const double fresh_had = lying(fresh, 0);
        for (u32 i = 0; i < 30; ++i) fresh.update({0.5f, 0.0f, 0.0f}, 104.0 - i * 3.0);
        GIANT_CHECK(lying(fresh, 0) < 0.05 * fresh_had + 1e-4);
    }
    for (u32 i = 0; i < 40; ++i) gale.update({0.5f, 0.0f, 0.0f}, 104.1 + i * 3.0);
    GIANT_CHECK(lying(gale, 0) < 0.01 * had + 1e-4 && gale.foam() < 0.01f);
}

GIANT_TEST("chop: the ripples for lakes and rivers run no one way, are told their steepness, and are the same every time") {
    const auto a = chop_ripples();
    const auto b = chop_ripples();
    for (u32 r = 0; r < k_ripple_fields; ++r) {
        const ChopField& f = a[r];
        GIANT_CHECK(f.tile == k_chop_tiles[r + 1]);
        GIANT_CHECK(f.lean.size() == static_cast<usize>(k_chop_size) * k_chop_size * 4);
        GIANT_CHECK(f.lean == b[r].lean);
        double xx = 0.0, zz = 0.0;
        for (usize i = 0; i < f.lean.size(); i += 4) {
            GIANT_CHECK(std::isfinite(f.lean[i]) && std::isfinite(f.lean[i + 1]));
            xx += static_cast<double>(f.lean[i]) * f.lean[i];
            zz += static_cast<double>(f.lean[i + 1]) * f.lean[i + 1];
            GIANT_CHECK(f.lean[i + 2] == 0.0f && f.lean[i + 3] == f.lean[3]);
        }
        const double samples = static_cast<double>(f.lean.size() / 4);
        // (As steep along x as along z, within a fifth; and the steepness told is theirs together.)
        GIANT_CHECK(xx > 0.8 * zz && zz > 0.8 * xx);
        GIANT_CHECK(f.lean[3] > 0.03f && f.lean[3] < 0.5f);
        GIANT_CHECK(std::fabs(std::sqrt((xx + zz) / samples) - f.lean[3]) < 1e-4);
    }
}
