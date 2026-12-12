// Skin relief's arithmetic (src/relief.h; shaders/relief.slang does the
// same on the GPU): edges cut by their own length on screen, the patch's
// grid, where its points slide on edges cut coarser, the budget step and
// the words the GPU keeps.
#include "relief.h"

#include "giant/geometry/mesh.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

// A point of the triangle (0, 0), (1, 0), (0, 1) by its corners' weights.
struct Flat {
    double x = 0.0;
    double y = 0.0;
};
Flat flat_of(const std::array<float, 3>& w) { return {w[1], w[2]}; }
Flat flat_of(ReliefPoint p, u32 n) { return {static_cast<double>(p.b) / n, static_cast<double>(p.c) / n}; }
double area(Flat a, Flat b, Flat c) { return 0.5 * ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)); }

} // namespace

GIANT_TEST("relief: an edge is cut by its length on screen, at most 2^levels, coarser at each budget step") {
    // A metre long, 10 m away, 1000 pixels a metre at a metre: 100 pixels, 25 segments of 4.
    const float px = relief_edge_pixels({0, 0, -10}, {1, 0, -10}, {0.5f, 0, 0}, 1000.0f, 0.1f);
    GIANT_CHECK(std::fabs(px - 100.0f) < 1e-3f);
    // The same either way round (both triangles sharing an edge see it alike).
    GIANT_CHECK(relief_edge_pixels({1, 0, -10}, {0, 0, -10}, {0.5f, 0, 0}, 1000.0f, 0.1f) == px);
    GIANT_CHECK(relief_segments(px, 0, 6) == 25);
    GIANT_CHECK(relief_segments(px, 0, 4) == 16);    // capped by its levels
    GIANT_CHECK(relief_segments(px, 0, 0) == 1);     // 0: not refined
    GIANT_CHECK(relief_segments(px, 0, 9) == 25);    // (levels past 6 are 6)
    GIANT_CHECK(relief_segments(1000.0f, 0, 9) == 64);
    GIANT_CHECK(relief_segments(4.0f, 0, 6) == 1);   // at the target: not cut
    GIANT_CHECK(relief_segments(4.01f, 0, 6) == 2);
    GIANT_CHECK(relief_segments(std::numeric_limits<float>::quiet_NaN(), 0, 6) == 1);
    GIANT_CHECK(relief_segments(std::numeric_limits<float>::infinity(), 0, 6) == 64);
    GIANT_CHECK(relief_segments(-3.0f, 0, 6) == 1);
    // Each step 2^(1/2) coarser: never more segments, and two steps halve them.
    for (u32 k = 0; k + 1 < k_relief_steps; ++k) {
        GIANT_CHECK(relief_segments(px, k + 1, 6) <= relief_segments(px, k, 6));
    }
    GIANT_CHECK(std::fabs(relief_step_scale(2) - 2.0f) < 1e-6f);
    GIANT_CHECK(relief_segments(px, 2, 6) == 13); // 100 / 8, rounded up
    // Nearer than the near plane counts as at it.
    GIANT_CHECK(relief_edge_pixels({0, 0, 0}, {1, 0, 0}, {0.5f, 0, 0}, 1000.0f, 0.1f) == 10000.0f);
}

GIANT_TEST("relief: a patch's grid covers its triangle once, every small triangle turned as the triangle") {
    for (u32 n = 1; n <= 64; n = n < 8 ? n + 1 : n * 2) {
        double total = 0.0;
        // Each directed edge once: an inside edge both ways, an outside one (on the triangle's) one way.
        std::set<std::pair<std::array<u32, 3>, std::array<u32, 3>>> edges;
        for (u32 t = 0; t < n * n; ++t) {
            const std::array<ReliefPoint, 3> tri = relief_grid_triangle(n, t);
            for (const ReliefPoint& p : tri) GIANT_CHECK(p.a + p.b + p.c == n);
            const double a = area(flat_of(tri[0], n), flat_of(tri[1], n), flat_of(tri[2], n));
            GIANT_CHECK(std::fabs(a - 0.5 / (n * n)) < 1e-12);
            total += a;
            for (u32 e = 0; e < 3; ++e) {
                const ReliefPoint p = tri[e];
                const ReliefPoint q = tri[(e + 1) % 3];
                GIANT_CHECK(edges.insert({{p.a, p.b, p.c}, {q.a, q.b, q.c}}).second);
            }
        }
        GIANT_CHECK(std::fabs(total - 0.5) < 1e-9);
        for (const auto& [p, q] : edges) {
            const bool outside = (p[0] == 0 && q[0] == 0) || (p[1] == 0 && q[1] == 0) || (p[2] == 0 && q[2] == 0);
            GIANT_CHECK(outside != (edges.count({q, p}) == 1));
        }
    }
}

GIANT_TEST("relief: points slid to coarser edges turn no triangle over and land on that edge's own cuts") {
    // Every way of cutting three edges up to 12 (the patch's N their most).
    for (u32 s0 = 1; s0 <= 12; ++s0) {
        for (u32 s1 = 1; s1 <= 12; ++s1) {
            for (u32 s2 = 1; s2 <= 12; ++s2) {
                const std::array<u32, 3> segments{s0, s1, s2};
                const u32 n = std::max({s0, s1, s2});
                double total = 0.0;
                std::array<std::set<u32>, 3> cuts;
                bool flipped = false;
                bool off = false;
                for (u32 t = 0; t < n * n; ++t) {
                    const std::array<ReliefPoint, 3> tri = relief_grid_triangle(n, t);
                    std::array<Flat, 3> at;
                    for (u32 i = 0; i < 3; ++i) {
                        const ReliefSpot s = relief_spot(tri[i], n, segments);
                        at[i] = flat_of(s.weights);
                        if (s.edge < 3) {
                            off = off || s.step > segments[s.edge];
                            if (s.step > 0 && s.step < segments[s.edge]) cuts[s.edge].insert(s.step);
                        }
                        if (s.corner < 3) off = off || s.weights[s.corner] != 1.0f;
                    }
                    const double a = area(at[0], at[1], at[2]);
                    flipped = flipped || a < -1e-12;
                    total += a;
                }
                GIANT_CHECK(!flipped && !off);
                GIANT_CHECK(std::fabs(total - 0.5) < 1e-6); // folded ones are nothing: still covered once
                // Every cut of each edge is a grid point's: the edge is drawn with exactly its own points.
                for (u32 e = 0; e < 3; ++e) GIANT_CHECK(cuts[e].size() == segments[e] - 1);
            }
        }
    }
}

GIANT_TEST("relief: two triangles sharing an edge put the same points on it, whatever their other edges") {
    // Triangle one: corners P, Q, R (edge 0 is P to Q); triangle two: Q, P, S (its edge 0 is Q to P).
    for (u32 shared = 1; shared <= 16; ++shared) {
        for (const auto& [o1, o2] : {std::pair<u32, u32>{1, 1}, {16, 3}, {5, 9}, {2, 16}}) {
            std::set<std::pair<u32, u32>> one; // P's share and Q's, in `shared`ths
            std::set<std::pair<u32, u32>> two;
            const std::array<u32, 3> a{shared, o1, o2};
            const std::array<u32, 3> b{shared, o2, o1};
            const u32 na = std::max({shared, o1, o2});
            const u32 nb = na;
            for (u32 t = 0; t < na * na; ++t) {
                for (const ReliefPoint& p : relief_grid_triangle(na, t)) {
                    const ReliefSpot s = relief_spot(p, na, a);
                    if (s.edge == 0 && s.step > 0 && s.step < shared) one.insert({shared - s.step, s.step}); // (P's, Q's)
                }
            }
            for (u32 t = 0; t < nb * nb; ++t) {
                for (const ReliefPoint& p : relief_grid_triangle(nb, t)) {
                    const ReliefSpot s = relief_spot(p, nb, b);
                    if (s.edge == 0 && s.step > 0 && s.step < shared) two.insert({s.step, shared - s.step}); // (from Q: P's is its step)
                }
            }
            GIANT_CHECK(one == two);
            GIANT_CHECK(one.size() + 1 == shared); // every cut, the corners apart
        }
    }
}

GIANT_TEST("relief: the frame's budget step is the first that fits") {
    const std::array<u32, 8> need{900, 500, 300, 200, 100, 50, 25, 10};
    const std::array<u32, 8> none{};
    // The first pass's need is grown by half (room for the second pass's).
    GIANT_CHECK(relief_pick_step(need, none, 1350) == 0);
    GIANT_CHECK(relief_pick_step(need, none, 1349) == 1);
    GIANT_CHECK(relief_pick_step(need, none, 750) == 1);
    GIANT_CHECK(relief_pick_step(need, none, 180) == 4);
    GIANT_CHECK(relief_pick_step(need, none, 14) == k_relief_no_step);
    GIANT_CHECK(relief_pick_step({}, none, 100) == k_relief_no_step);
    // Last frame's whole need, where it is larger, rules: a second pass that took much
    // (a view just uncovered) keeps its room next frame.
    const std::array<u32, 8> last{2000, 1200, 700, 400, 150, 60, 30, 12};
    GIANT_CHECK(relief_pick_step(need, last, 1350) == 1);
    GIANT_CHECK(relief_pick_step(need, last, 700) == 2);
    GIANT_CHECK(relief_pick_step(need, last, 160) == 4);
    GIANT_CHECK(relief_pick_step(need, {}, 1350) == 0); // (none kept: nothing)
}

GIANT_TEST("relief: the expected need grows the first pass's, never wraps, and keeps last frame's") {
    GIANT_CHECK(relief_expected_need(0, 0) == 0);
    GIANT_CHECK(relief_expected_need(100, 0) == 150);
    GIANT_CHECK(relief_expected_need(101, 0) == 152); // (rounded up)
    GIANT_CHECK(relief_expected_need(100, 400) == 400);
    GIANT_CHECK(relief_expected_need(0xFFFF'FFFFu, 0) == 0xFFFF'FFFFu);
    GIANT_CHECK(relief_expected_need(3'000'000'000u, 5) == 0xFFFF'FFFFu);
}

GIANT_TEST("relief: an edge is pinned (never cut) only when both its ends are fixed and flat") {
    using geometry::k_relief_fixed;
    using geometry::k_relief_flat;
    using geometry::k_relief_vertex;
    const u32 pinned = k_relief_vertex | k_relief_fixed | k_relief_flat;
    GIANT_CHECK(relief_edge_pinned(pinned, pinned));
    GIANT_CHECK(!relief_edge_pinned(pinned, k_relief_vertex)); // (an edge from a border inward)
    GIANT_CHECK(!relief_edge_pinned(pinned, k_relief_vertex | k_relief_fixed)); // (a uv seam's end is rounded)
    GIANT_CHECK(!relief_edge_pinned(k_relief_vertex | k_relief_fixed, k_relief_vertex | k_relief_fixed));
    GIANT_CHECK(!relief_edge_pinned(k_relief_vertex | k_relief_flat, pinned));
}

GIANT_TEST("relief: patches and refined triangles pack into the GPU's words") {
    const u32 entry = k_relief_most_entries - 1;
    const u32 word = relief_patch_word(entry, 127);
    GIANT_CHECK((word & (k_relief_most_entries - 1)) == entry && (word >> 22) == 127);
    GIANT_CHECK(relief_patch_word(5, 3) == (5u | (3u << 22)));
    const u32 cut = relief_segments_word({64, 1, 17});
    GIANT_CHECK((cut & 63u) == 63 && ((cut >> 6) & 63u) == 0 && ((cut >> 12) & 63u) == 16);
    // A patch's most triangles (64^2) fit its 12 bits; the most patches its 20.
    static_assert((1u << (2 * k_relief_most_levels)) <= 4096);
    const u32 t = relief_triangle_word(k_relief_most_patches - 1, 4095);
    GIANT_CHECK((t >> 12) == k_relief_most_patches - 1 && (t & 0xFFFu) == 4095);
}
