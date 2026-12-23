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
        const double spread = static_cast<double>(f.lean[i * 4 + 2]) + f.lean[i * 4 + 3];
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
    GIANT_CHECK(std::fabs(f.lean[at * 4 + 2] - (f.move[(at + 1) * 4] - f.move[(at - 1) * 4]) * per) < 1e-5f);
    GIANT_CHECK(std::fabs(f.move[at * 4 + 3] - (f.move[(at + n) * 4] - f.move[(at - n) * 4]) * per) < 1e-5f);
    // The height at a sample's place is the three cascades' samples there; a tile on, the first's again.
    const double x = 50.0 * f.tile / n;
    const double z = 40.0 * f.tile / n;
    const float others = sea.height(x, z) - f.move[at * 4 + 1];
    GIANT_CHECK(std::fabs(others) < 4.0f * sea.roughness() + 0.01f);
    GIANT_CHECK(std::isfinite(sea.height(-1234567.25, 7654321.5)));
    GIANT_CHECK(sea.height(std::nan(""), 0.0) == 0.0f);
}
