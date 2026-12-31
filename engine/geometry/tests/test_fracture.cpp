#include "giant/geometry/fracture.h"
#include "giant/geometry/roughen.h"

#include "giant/core/jobs.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>

using namespace giant;
using namespace giant::geometry;

namespace {

constexpr u16 k_inside = 7;

float volume(const TriangleMesh& m) {
    if (m.indices.empty()) return 0.0f;
    const Vec3 o = m.vertices[m.indices[0]].position; // (far from the origin the products would lose it)
    double v = 0.0;
    for (usize t = 0; t + 2 < m.indices.size(); t += 3) {
        const Vec3 a = m.vertices[m.indices[t]].position - o;
        const Vec3 b = m.vertices[m.indices[t + 1]].position - o;
        const Vec3 c = m.vertices[m.indices[t + 2]].position - o;
        v += static_cast<double>(dot(a, cross(b, c)));
    }
    return static_cast<float>(v / 6.0);
}

using Place = std::tuple<float, float, float>;
Place place(const Vec3& p) { return {p.x, p.y, p.z}; }

// Every edge, by where its ends are, met as often each way: a closed surface, turned one way.
// Cuts that pass a hair from a corner can leave slivers finer than a millimetre whose edges do
// not meet to the last bit: edges left unmet must add up to under a millimetre (`slack`, where
// places themselves are coarser).
bool closed(const TriangleMesh& m, double slack = 1e-3) {
    std::map<std::pair<Place, Place>, int> edges;
    for (usize t = 0; t + 2 < m.indices.size(); t += 3)
        for (usize k = 0; k < 3; ++k) {
            const Place a = place(m.vertices[m.indices[t + k]].position);
            const Place b = place(m.vertices[m.indices[t + (k + 1) % 3]].position);
            if (a == b) continue;
            ++edges[{a, b}];
        }
    double unmet = 0.0;
    for (const auto& [e, n] : edges) {
        const auto back = edges.find({e.second, e.first});
        if (back != edges.end() && back->second == n) continue;
        const auto [ax, ay, az] = e.first;
        const auto [bx, by, bz] = e.second;
        unmet += std::sqrt(static_cast<double>((ax - bx) * (ax - bx) + (ay - by) * (ay - by) + (az - bz) * (az - bz)));
    }
    return unmet < slack;
}

TriangleMesh box(Vec3 low, Vec3 high, bool inward = false) {
    TriangleMesh c = make_cube();
    for (Vertex& v : c.vertices) {
        v.position = {low.x + (v.position.x + 0.5f) * (high.x - low.x), low.y + (v.position.y + 0.5f) * (high.y - low.y),
                      low.z + (v.position.z + 0.5f) * (high.z - low.z)};
        if (inward) v.normal = -v.normal;
    }
    if (inward)
        for (usize t = 0; t + 2 < c.indices.size(); t += 3) std::swap(c.indices[t + 1], c.indices[t + 2]);
    return c;
}

void append(TriangleMesh& to, const TriangleMesh& from) {
    const u32 base = static_cast<u32>(to.vertices.size());
    to.vertices.insert(to.vertices.end(), from.vertices.begin(), from.vertices.end());
    for (const u32 i : from.indices) to.indices.push_back(base + i);
}

// A room: walls, floor and roof 20 cm thick round a hollow inside (the cuts through it are rings).
TriangleMesh room() {
    TriangleMesh m = box({-3.0f, 0.0f, -2.0f}, {3.0f, 3.0f, 2.0f});
    append(m, box({-2.8f, 0.2f, -1.8f}, {2.8f, 2.8f, 1.8f}, true));
    return m;
}

void check_pieces(const CutResult& r, float whole_volume, double slack = 1e-3) {
    GIANT_CHECK(r.ok());
    float first = 0.0f;
    std::map<u32, float> under;
    for (const CutPiece& p : r.pieces) {
        GIANT_CHECK(closed(p.mesh, slack));
        GIANT_CHECK(p.triangle_materials.size() * 3 == p.mesh.indices.size());
        const float v = volume(p.mesh);
        GIANT_CHECK(v > 0.0f); // faces outward
        if (p.level == 1)
            first += v;
        else
            under[p.parent] += v;
    }
    GIANT_CHECK_NEAR(first, whole_volume, 1e-3f * whole_volume);
    for (const auto& [parent, v] : under) GIANT_CHECK_NEAR(v, volume(r.pieces[parent].mesh), 2e-3f * volume(r.pieces[parent].mesh) + 1e-6f);
    GIANT_CHECK(r.open_pieces == 0);
}

} // namespace

GIANT_TEST("fracture: a solid cuts into closed pieces that fill it, two levels, cut faces marked inside") {
    const TriangleMesh cube = box({0.0f, 0.0f, 0.0f}, {2.0f, 2.0f, 2.0f});
    const std::vector<u16> mats(cube.indices.size() / 3, 2);
    const CutResult r = cut_mesh(cube, mats, k_inside, BreakStyle::chunks, 16, 4, 11);
    check_pieces(r, 8.0f);
    u32 first = 0, second = 0, inside = 0, outside = 0;
    for (const CutPiece& p : r.pieces) {
        (p.level == 1 ? first : second) += 1;
        for (const u16 m : p.triangle_materials) (m == k_inside ? inside : outside) += 1;
        GIANT_CHECK(p.level == 1 ? p.parent == k_cut_no_parent : r.pieces[p.parent].level == 1);
    }
    GIANT_CHECK(first >= 12 && first <= 16);
    GIANT_CHECK(second >= first * 2);
    GIANT_CHECK(inside > 0 && outside > 0);
    // The same seed cuts the same.
    const CutResult again = cut_mesh(cube, mats, k_inside, BreakStyle::chunks, 16, 4, 11);
    GIANT_CHECK(again.pieces.size() == r.pieces.size());
    bool same = again.pieces.size() == r.pieces.size();
    for (usize i = 0; same && i < r.pieces.size(); ++i)
        same = r.pieces[i].mesh.vertices.size() == again.pieces[i].mesh.vertices.size() &&
               std::memcmp(r.pieces[i].mesh.vertices.data(), again.pieces[i].mesh.vertices.data(), r.pieces[i].mesh.vertices.size() * sizeof(Vertex)) == 0;
    GIANT_CHECK(same);
    const CutResult other = cut_mesh(cube, mats, k_inside, BreakStyle::chunks, 16, 4, 12);
    GIANT_CHECK(other.ok() && std::fabs(volume(other.pieces[0].mesh) - volume(r.pieces[0].mesh)) > 1e-6f);
}

GIANT_TEST("fracture: a hollow room cuts into closed pieces, the cut faces through its walls rings with holes") {
    const TriangleMesh m = room();
    const float whole = volume(m);
    GIANT_CHECK_NEAR(whole, 6.0f * 3.0f * 4.0f - 5.6f * 2.6f * 3.6f, 1e-3f);
    for (const BreakStyle s : {BreakStyle::chunks, BreakStyle::courses, BreakStyle::grain, BreakStyle::shards, BreakStyle::crumbs, BreakStyle::few}) {
        u32 pieces = 0, under = 0;
        default_cut_counts(s, {}, pieces, under);
        const CutResult r = cut_mesh(m, {}, k_inside, s, pieces, under, 5);
        check_pieces(r, whole);
    }
    // Few seeds: cells far bigger than the room's wall, so cuts cross the hollow and leave rings.
    const CutResult r = cut_mesh(m, {}, k_inside, BreakStyle::few, 2, 0, 3);
    check_pieces(r, whole);
}

GIANT_TEST("fracture: a pole, a plank and a beam cut into strands whose ends lie at different heights") {
    struct Shape {
        const char* name;
        Vec3 size;
    };
    for (const Shape& shape : {Shape{"pole", {0.25f, 8.0f, 0.25f}}, Shape{"plank", {0.2f, 3.0f, 0.03f}}, Shape{"beam", {6.0f, 0.3f, 0.2f}},
                               Shape{"trunk", {1.0f, 20.0f, 1.0f}}, Shape{"post", {0.1f, 1.0f, 0.1f}}}) {
        const Vec3 half = shape.size * 0.5f;
        const TriangleMesh m = box(half * -1.0f, half);
        const bool level = shape.size.x > shape.size.y;
        const float length_of = std::max(shape.size.x, shape.size.y);
        for (const u32 seed : {1u, 2u, 3u}) {
            u32 pieces = 0, under = 0;
            default_cut_counts(BreakStyle::grain, {}, pieces, under);
            const CutResult r = cut_mesh(m, {}, k_inside, BreakStyle::grain, pieces, under, seed);
            check_pieces(r, volume(m));
            std::vector<std::array<float, 2>> strands; // each's reach along it
            for (const CutPiece& p : r.pieces) {
                if (p.level != 1) continue;
                float lo = 1e9f, hi = -1e9f;
                for (const Vertex& v : p.mesh.vertices) {
                    const float at = level ? v.position.x : v.position.y;
                    lo = std::min(lo, at);
                    hi = std::max(hi, at);
                }
                strands.push_back({lo, hi});
            }
            GIANT_CHECK(strands.size() >= 4 && strands.size() <= 48);
            // Broken across anywhere, some strands run on through the break.
            u32 clean = 0, looks = 0;
            for (float at = -0.4f * length_of; at < 0.4f * length_of; at += 0.01f * length_of) {
                ++looks;
                clean += std::none_of(strands.begin(), strands.end(), [&](const auto& s) { return s[0] < at - 0.02f * length_of && s[1] > at + 0.02f * length_of; });
            }
            GIANT_CHECK(looks > 70 && clean <= looks / 20);
        }
    }
}

GIANT_TEST("fracture: wood splits long along its longest side, brick in courses wider than tall") {
    const TriangleMesh pole = box({-0.15f, 0.0f, -0.15f}, {0.15f, 6.0f, 0.15f});
    const CutResult wood = cut_mesh(pole, {}, k_inside, BreakStyle::grain, 10, 0, 1);
    const CutResult even = cut_mesh(pole, {}, k_inside, BreakStyle::chunks, 10, 0, 1);
    check_pieces(wood, volume(pole));
    check_pieces(even, volume(pole));
    const auto mean_length = [](const CutResult& r) {
        float sum = 0.0f;
        for (const CutPiece& p : r.pieces) {
            float lo = 1e9f, hi = -1e9f;
            for (const Vertex& v : p.mesh.vertices) lo = std::min(lo, v.position.y), hi = std::max(hi, v.position.y);
            sum += hi - lo;
        }
        return sum / static_cast<float>(r.pieces.size());
    };
    GIANT_CHECK(mean_length(wood) > mean_length(even) * 1.5f);

    const TriangleMesh wall = box({0.0f, 0.0f, 0.0f}, {6.0f, 3.0f, 0.25f});
    const CutResult brick = cut_mesh(wall, {}, k_inside, BreakStyle::courses, 24, 0, 9);
    check_pieces(brick, volume(wall));
    float wide = 0.0f, tall = 0.0f;
    for (const CutPiece& p : brick.pieces) {
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (const Vertex& v : p.mesh.vertices) x0 = std::min(x0, v.position.x), x1 = std::max(x1, v.position.x), y0 = std::min(y0, v.position.y), y1 = std::max(y1, v.position.y);
        wide += x1 - x0;
        tall += y1 - y0;
    }
    GIANT_CHECK(wide > tall * 1.3f);
}

GIANT_TEST("fracture: glass breaks in small shards near its middle, larger toward its edges") {
    const TriangleMesh pane = box({-1.0f, 0.0f, -0.005f}, {1.0f, 2.0f, 0.005f});
    const CutResult r = cut_mesh(pane, {}, k_inside, BreakStyle::shards, 24, 0, 4);
    check_pieces(r, volume(pane));
    float near = 0.0f, far = 0.0f;
    u32 near_n = 0, far_n = 0;
    for (const CutPiece& p : r.pieces) {
        Vec3 mid{};
        for (const Vertex& v : p.mesh.vertices) mid += v.position;
        mid = mid / static_cast<float>(p.mesh.vertices.size());
        const float d = length(mid - Vec3{0.0f, 1.0f, 0.0f});
        if (d < 0.5f)
            near += volume(p.mesh), ++near_n;
        else if (d > 0.9f)
            far += volume(p.mesh), ++far_n;
    }
    GIANT_CHECK(near_n > 0 && far_n > 0);
    GIANT_CHECK(near / static_cast<float>(near_n) < far / static_cast<float>(far_n));
}

GIANT_TEST("fracture: small, open and bad meshes") {
    // A 20 cm brick gets few pieces, not 24 crumbs of nothing.
    const TriangleMesh small = box({0.0f, 0.0f, 0.0f}, {0.2f, 0.1f, 0.1f});
    const CutResult r = cut_mesh(small, {}, k_inside, BreakStyle::chunks, 24, 6, 2);
    check_pieces(r, volume(small));
    u32 first = 0;
    for (const CutPiece& p : r.pieces) first += p.level == 1;
    GIANT_CHECK(first <= 2);
    // A sphere's seams (its vertices split there) still close.
    const TriangleMesh ball = make_sphere(24, 12);
    check_pieces(cut_mesh(ball, {}, k_inside, BreakStyle::chunks, 12, 3, 8), volume(ball));
    // An open sheet cuts, its cut faces left open (counted).
    TriangleMesh sheet = make_plane();
    for (Vertex& v : sheet.vertices) v.position = v.position * 4.0f;
    const CutResult open = cut_mesh(sheet, {}, k_inside, BreakStyle::chunks, 8, 0, 2);
    GIANT_CHECK(open.ok() && open.pieces.size() >= 2 && open.open_pieces > 0);
    // A box with no lid is cut, the pieces at its missing face counted as open and no other.
    TriangleMesh lidless = box({0.0f, 0.0f, 0.0f}, {2.0f, 2.0f, 2.0f});
    lidless.indices.resize(30);
    const CutResult lid = cut_mesh(lidless, {}, k_inside, BreakStyle::chunks, 24, 0, 2);
    GIANT_CHECK(lid.ok() && lid.open_pieces > 0 && lid.open_pieces <= lid.pieces.size());
    // Inside out (a mirrored export): turned out. Two sheets back to back: refused, nothing to cut.
    check_pieces(cut_mesh(box({0.0f, 0.0f, 0.0f}, {2.0f, 2.0f, 2.0f}, true), {}, k_inside, BreakStyle::chunks, 12, 3, 2), 8.0f);
    GIANT_CHECK(!cut_mesh(box({0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 2.0f}), {}, k_inside, BreakStyle::chunks, 12, 0, 2).ok());
    // Normals and texture places that are not numbers do not reach the pieces.
    TriangleMesh odd = box({0.0f, 0.0f, 0.0f}, {2.0f, 2.0f, 2.0f});
    odd.vertices[0].normal.x = std::nanf("");
    odd.vertices[1].uv.u = INFINITY;
    bool numbers = true;
    for (const CutPiece& p : cut_mesh(odd, {}, k_inside, BreakStyle::chunks, 12, 0, 2).pieces)
        for (const Vertex& v : p.mesh.vertices) numbers = numbers && std::isfinite(v.normal.x + v.normal.y + v.normal.z) && std::isfinite(v.uv.u + v.uv.v);
    GIANT_CHECK(numbers);
    // Refused.
    GIANT_CHECK(!cut_mesh(small, {}, k_inside, BreakStyle::chunks, 1, 0, 1).ok());
    GIANT_CHECK(!cut_mesh(small, {}, k_inside, BreakStyle::chunks, k_most_cut_pieces + 1, 0, 1).ok());
    GIANT_CHECK(!cut_mesh(small, {}, k_inside, BreakStyle::chunks, 8, 1, 1).ok());
    GIANT_CHECK(!cut_mesh(TriangleMesh{}, {}, k_inside, BreakStyle::chunks, 8, 0, 1).ok());
    TriangleMesh bad = small;
    bad.indices[0] = 9999;
    GIANT_CHECK(!cut_mesh(bad, {}, k_inside, BreakStyle::chunks, 8, 0, 1).ok());
    bad = small;
    bad.vertices[0].position.x = std::nanf("");
    GIANT_CHECK(!cut_mesh(bad, {}, k_inside, BreakStyle::chunks, 8, 0, 1).ok());
    BreakStyle s{};
    GIANT_CHECK(break_style_from_string("grain", s) && s == BreakStyle::grain && !break_style_from_string("mush", s));
}

namespace {

// A prism whose outline goes in and out `teeth` times.
TriangleMesh gear(u32 teeth) {
    TriangleMesh m;
    const auto add = [&](float x, float y, float z) {
        Vertex v;
        v.position = {x, y, z};
        m.vertices.push_back(v);
    };
    add(0.0f, 0.0f, 0.0f);
    add(0.0f, 1.0f, 0.0f);
    const u32 n = teeth * 2;
    for (u32 i = 0; i < n; ++i) {
        const float a = 2.0f * k_pi * static_cast<float>(i) / static_cast<float>(n), r = i % 2 != 0 ? 1.0f : 0.6f;
        add(r * std::cos(a), 0.0f, r * std::sin(a));
        add(r * std::cos(a), 1.0f, r * std::sin(a));
    }
    for (u32 i = 0; i < n; ++i) {
        const u32 a = 2 + 2 * i, b = 2 + 2 * ((i + 1) % n);
        for (const u32 k : {0u, a, b, 1u, b + 1, a + 1, a, a + 1, b + 1, a, b + 1, b}) m.indices.push_back(k);
    }
    return m;
}

TriangleMesh moved(TriangleMesh m, const Vec3& by) {
    for (Vertex& v : m.vertices) v.position = v.position + by;
    return m;
}

TriangleMesh table(float sunk) {
    TriangleMesh m = box({-1.0f, 0.7f, -0.6f}, {1.0f, 0.75f, 0.6f});
    for (const float x : {-0.9f, 0.8f})
        for (const float z : {-0.5f, 0.4f}) append(m, box({x, 0.0f, z}, {x + 0.1f, 0.7f + sunk, z + 0.1f}));
    return m;
}

} // namespace

GIANT_TEST("fracture stress: parts that overlap or touch, many teeth, far from the origin: closed at every seed") {
    struct Case {
        const char* name;
        TriangleMesh mesh;
        double slack = 1e-3;
    };
    const TriangleMesh cube = box({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f});
    TriangleMesh beam = cube, edge = cube, nested = box({-3.0f, -3.0f, -3.0f}, {3.0f, 3.0f, 3.0f}), twice = cube;
    append(beam, box({-3.0f, -0.2f, -0.2f}, {3.0f, 0.2f, 0.2f}));
    append(edge, box({1.0f, 1.0f, -1.0f}, {3.0f, 3.0f, 1.0f}));
    append(nested, cube);
    append(twice, cube);
    const Case cases[] = {{"cube", cube},
                          {"table, legs touching", table(0.0f)},
                          {"table, legs sunk in", table(0.02f)},
                          {"beam through a block", beam},
                          {"two boxes at an edge", edge},
                          {"box in a box", nested},
                          {"every triangle twice", twice},
                          {"gear", gear(60)},
                          {"100 m out", moved(cube, {100.0f, 70.0f, -100.0f})},
                          {"1 km out", moved(cube, {1000.0f, 700.0f, -1000.0f}), 5e-3},
                          {"10 km out", moved(table(0.02f), {10000.0f, 700.0f, -10000.0f}), 5e-2}};
    for (const Case& c : cases) {
        const float whole = volume(c.mesh);
        for (u32 seed = 0; seed < 6; ++seed) { // one of each style
            const BreakStyle style = static_cast<BreakStyle>(seed % 6);
            const CutResult r = cut_mesh(c.mesh, {}, k_inside, style, 24, 6, 100 + seed);
            float first = 0.0f;
            usize bad = 0;
            for (const CutPiece& p : r.pieces) {
                bad += !closed(p.mesh, c.slack) || volume(p.mesh) <= 0.0f;
                if (p.level == 1) first += volume(p.mesh);
            }
            if (!r.ok() || bad > 0 || r.open_pieces > 0 || std::fabs(first - whole) > 2e-3f * whole)
                std::printf("  %s, seed %u: %zu of %zu pieces bad, %u open, volume %.5f of %.5f %s\n", c.name, seed, bad, r.pieces.size(),
                            r.open_pieces, static_cast<double>(first), static_cast<double>(whole), r.error.c_str());
            GIANT_CHECK(r.ok() && bad == 0 && r.open_pieces == 0 && std::fabs(first - whole) <= 2e-3f * whole);
        }
    }
}

GIANT_TEST("fracture: things apart from each other in one cell are pieces of their own; threads cut the same") {
    TriangleMesh fence;
    for (u32 i = 0; i < 40; ++i) append(fence, box({static_cast<float>(i) * 0.3f, 0.0f, 0.0f}, {static_cast<float>(i) * 0.3f + 0.1f, 1.5f, 0.1f}));
    const CutResult r = cut_mesh(fence, {}, k_inside, BreakStyle::chunks, 24, 4, 3);
    check_pieces(r, volume(fence));
    usize wide = 0; // of more than one post (one with a sliver of another: too small for a piece of its own)
    for (const CutPiece& p : r.pieces) {
        float x0 = 1e9f, x1 = -1e9f;
        for (const Vertex& v : p.mesh.vertices) x0 = std::min(x0, v.position.x), x1 = std::max(x1, v.position.x);
        wide += x1 - x0 > 0.11f;
    }
    GIANT_CHECK(r.pieces.size() > 60 && wide * 10 < r.pieces.size());
    JobSystem jobs(3);
    const CutResult same = cut_mesh(fence, {}, k_inside, BreakStyle::chunks, 24, 4, 3, &jobs);
    bool equal = same.pieces.size() == r.pieces.size();
    for (usize i = 0; equal && i < r.pieces.size(); ++i)
        equal = r.pieces[i].parent == same.pieces[i].parent && r.pieces[i].mesh.vertices.size() == same.pieces[i].mesh.vertices.size() &&
                std::memcmp(r.pieces[i].mesh.vertices.data(), same.pieces[i].mesh.vertices.data(), r.pieces[i].mesh.vertices.size() * sizeof(Vertex)) == 0;
    GIANT_CHECK(equal);
}

namespace {

// Whether `p` lies in the convex hull of `points`, more than about `slack` deep in: from the
// corner nearest it, step by step to the nearest place of the hull (Frank and Wolfe).
bool in_hull(const std::vector<Vec3>& points, const Vec3& p, float slack) {
    Vec3 at = points[0];
    for (u32 step = 0; step < 4000; ++step) {
        const Vec3 to = p - at;
        if (length(to) < slack) return true;
        const Vec3* far = &points[0];
        for (const Vec3& q : points)
            if (dot(q, to) > dot(*far, to)) far = &q;
        if (dot(*far - p, to) < 0.0f) return false; // a plane between them
        const Vec3 way = *far - at;
        const float along = std::clamp(dot(to, way) / std::max(length_squared(way), 1e-12f), 0.0f, 1.0f);
        at = at + way * along;
    }
    return length(p - at) < slack;
}

} // namespace

GIANT_TEST("fracture: collision parts nobody wants any more are given up") {
    std::atomic<bool> stop{false};
    GIANT_CHECK(convex_parts(room(), 16, &stop).size() == 6); // (not asked to: as ever)
    stop.store(true);
    GIANT_CHECK(convex_parts(room(), 16, &stop).empty());
}

GIANT_TEST("fracture: collision parts leave rooms and doorways open and cover the walls") {
    GIANT_CHECK(convex_parts(box({0.0f, 0.0f, 0.0f}, {1.0f, 2.0f, 1.0f}), 8).size() == 1);
    GIANT_CHECK(convex_parts(room(), 16).size() == 6); // four walls, a floor and a roof
    // A wall with a doorway, of one outline (a C of 3 boxes joined): and the room.
    TriangleMesh wall = box({0.0f, 0.0f, 0.0f}, {2.0f, 3.0f, 0.25f});
    append(wall, box({3.2f, 0.0f, 0.0f}, {6.0f, 3.0f, 0.25f}));
    append(wall, box({2.0f, 2.2f, 0.0f}, {3.2f, 3.0f, 0.25f}));
    for (const BreakStyle style : {BreakStyle::chunks, BreakStyle::courses, BreakStyle::few, BreakStyle::crumbs}) {
        for (u32 seed = 1; seed < 4; ++seed) {
            for (const bool is_room : {false, true}) {
                const CutResult r = cut_mesh(is_room ? room() : wall, {}, k_inside, style, style == BreakStyle::few ? 6 : 24, 0, seed);
                std::vector<std::vector<Vec3>> parts;
                for (const CutPiece& p : r.pieces)
                    for (auto& h : convex_parts(p.mesh, 12)) parts.push_back(std::move(h));
                const auto solid = [&](const Vec3& p) {
                    return std::any_of(parts.begin(), parts.end(), [&](const std::vector<Vec3>& h) { return in_hull(h, p, 0.01f); });
                };
                u32 blocked = 0, open = 0, missed = 0;
                for (u32 x = 0; x < 6; ++x)
                    for (u32 y = 0; y < 6; ++y) {
                        const float fx = (static_cast<float>(x) + 0.5f) / 6.0f, fy = (static_cast<float>(y) + 0.5f) / 6.0f;
                        // In the doorway 10 cm clear of its sides, or in the room 30 cm clear of its walls; and in a wall.
                        const Vec3 clear = is_room ? Vec3{-2.5f + 5.0f * fx, 0.5f + 2.0f * fy, -1.5f + 3.0f * static_cast<float>((x * 5 + y) % 6) / 5.0f}
                                                   : Vec3{2.1f + 1.0f * fx, 0.05f + 2.05f * fy, 0.125f};
                        const Vec3 in = is_room ? Vec3{-2.9f, 3.0f * fy, -2.0f + 4.0f * fx} : Vec3{2.0f * fx, 3.0f * fy, 0.125f};
                        ++open;
                        blocked += solid(clear);
                        missed += !solid(in);
                    }
                if (blocked > 0 || missed > 0)
                    std::printf("  %s, %s, seed %u: %u of %u open places blocked, %u wall places not solid (%zu parts)\n", is_room ? "room" : "doorway",
                                to_string(style), seed, blocked, open, missed, parts.size());
                GIANT_CHECK(blocked == 0 && missed == 0);
            }
        }
    }
}

GIANT_TEST("fracture stress: a detailed building at most pieces stays closed and quick") {
    // A room of fine walls (a sphere's worth of triangles in each) cut at the most pieces.
    TriangleMesh m = room();
    TriangleMesh ball = make_sphere(96, 48);
    for (Vertex& v : ball.vertices) v.position = v.position * 1.5f + Vec3{0.0f, 1.5f, 0.0f};
    append(m, ball);
    const float whole = volume(m);
    const giant::test::Work start;
    const CutResult r = cut_mesh(m, {}, k_inside, BreakStyle::chunks, k_most_cut_pieces, 8, 77);
    const double ms = start.ms();
    // The ball stands in the hollow: cuts through both are a ring with a disc inside its hole.
    check_pieces(r, whole);
    std::printf("  fracture stress: %zu pieces from %zu triangles in %.0f ms\n", r.pieces.size(), m.indices.size() / 3, ms);
    GIANT_CHECK(r.pieces.size() > 400);
#ifdef NDEBUG
    GIANT_CHECK(ms < 4000.0);
#endif
}

GIANT_TEST("fracture: cut edges get teeth, the same on both pieces that meet, within the outside") {
    struct Case {
        TriangleMesh mesh;
        BreakStyle style;
    };
    const Vec3 far{4000.0f, 0.0f, -2500.0f}; // (a building modelled away from the origin)
    // (Turned, no place is a round number: slivers' corners fall together as it is measured.)
    const auto turned = [](TriangleMesh m) {
        const Quat q = normalize(quat_from_axis_angle(normalize_or_zero(Vec3{0.3f, 1.0f, 0.2f}), 0.7f));
        for (Vertex& v : m.vertices) v.position = rotate(q, v.position), v.normal = rotate(q, v.normal), v.tangent = rotate(q, v.tangent);
        return m;
    };
    const std::vector<Case> cases{{box({-2.0f, 0.0f, -0.12f}, {2.0f, 3.0f, 0.12f}), BreakStyle::courses},
                                  {turned(box({-2.0f, 0.0f, -0.12f}, {2.0f, 3.0f, 0.12f})), BreakStyle::courses},
                                  {turned(box({-2.0f, 0.0f, -0.01f}, {2.0f, 3.0f, 0.01f})), BreakStyle::crumbs},
                                  {turned(room()), BreakStyle::chunks},
                                  {room(), BreakStyle::chunks},
                                  {box(Vec3{-3.0f, 0.0f, -0.1f} + far, Vec3{3.0f, 3.0f, 0.1f} + far), BreakStyle::crumbs}};
    for (const Case& c : cases) {
        const Roughen rough(c.mesh, c.style);
        CutResult r = cut_mesh(c.mesh, {}, k_inside, c.style, 24, 6, 5);
        GIANT_CHECK(r.ok());
        Vec3 low = c.mesh.vertices[0].position, high = low;
        for (const Vertex& v : c.mesh.vertices) {
            low = {std::min(low.x, v.position.x), std::min(low.y, v.position.y), std::min(low.z, v.position.z)};
            high = {std::max(high.x, v.position.x), std::max(high.y, v.position.y), std::max(high.z, v.position.z)};
        }
        const float coarse = length(low) > 100.0f ? 2e-3f : 1e-4f; // (what a place is good to there)
        std::vector<std::vector<std::array<Vec3, 2>>> rims(r.pieces.size()); // where the outside ends, first level
        usize before = 0, after = 0;
        float whole = 0.0f;
        double outside = 0.0, folded = 0.0;
        for (usize i = 0; i < r.pieces.size(); ++i) {
            CutPiece& p = r.pieces[i];
            before += p.mesh.indices.size() / 3;
            rough.apply(p.mesh, p.triangle_materials, k_inside);
            after += p.mesh.indices.size() / 3;
            GIANT_CHECK(p.triangle_materials.size() * 3 == p.mesh.indices.size());
            GIANT_CHECK(closed(p.mesh, 1e-2));
            for (const Vertex& v : p.mesh.vertices) {
                const Vec3& q = v.position;
                GIANT_CHECK(q.x >= low.x - coarse && q.y >= low.y - coarse && q.z >= low.z - coarse && q.x <= high.x + coarse && q.y <= high.y + coarse &&
                            q.z <= high.z + coarse);
                GIANT_CHECK(std::isfinite(v.uv.u + v.uv.v) && std::abs(length(v.normal) - 1.0f) < 1e-2f);
            }
            if (p.level != 1) continue;
            whole += volume(p.mesh);
            std::map<std::pair<Place, Place>, int> edges;
            for (usize t = 0; t < p.triangle_materials.size(); ++t) {
                if (p.triangle_materials[t] == k_inside) continue;
                std::array<Vec3, 3> q;
                for (usize k = 0; k < 3; ++k) q[k] = p.mesh.vertices[p.mesh.indices[t * 3 + k]].position;
                for (usize k = 0; k < 3; ++k) ++edges[{place(q[k]), place(q[(k + 1) % 3])}];
                // (The outside is flat here: its corners' normals are the way it looks.)
                const Vec3 n = cross(q[1] - q[0], q[2] - q[0]);
                const double area = 0.5 * static_cast<double>(length(n));
                outside += area;
                if (dot(n, p.mesh.vertices[p.mesh.indices[t * 3]].normal) < 0.0f) folded += area;
            }
            for (const auto& [e, n] : edges) {
                const auto back = edges.find({e.second, e.first});
                if (e.first == e.second || (back != edges.end() && back->second == n)) continue;
                const auto [ax, ay, az] = e.first;
                const auto [bx, by, bz] = e.second;
                rims[i].push_back({Vec3{ax, ay, az}, Vec3{bx, by, bz}});
            }
        }
        GIANT_CHECK_NEAR(whole, volume(c.mesh), 2e-3f * volume(c.mesh));
        // Every rim lies on another piece's all along: nothing opens between them.
        double all = 0.0, alone = 0.0;
        for (usize i = 0; i < rims.size(); ++i)
            for (const auto& [from, to] : rims[i])
                for (const float at : {0.17f, 0.5f, 0.83f}) {
                    const Vec3 q = from + (to - from) * at;
                    const double part = static_cast<double>(length(to - from)) / 3.0;
                    all += part;
                    bool met = false;
                    for (usize j = 0; j < rims.size() && !met; ++j)
                        for (usize k = 0; j != i && k < rims[j].size() && !met; ++k) {
                            const auto& [a, b] = rims[j][k];
                            const float t = std::clamp(dot(q - a, b - a) / std::max(dot(b - a, b - a), 1e-12f), 0.0f, 1.0f);
                            met = length(a + (b - a) * t - q) < std::max(3.0f * coarse, 2e-3f);
                        }
                    if (!met) alone += part;
                }
        std::printf("  %s: %zu triangles were %zu; %.1f m of rim, %.2f m with none across; %.2f m2 outside, %.4f folded\n", to_string(c.style), after,
                    before, all, alone, outside, folded);
        GIANT_CHECK(after > before + before / 20 && all > 20.0 && alone < (length(low) > 100.0f ? 0.03 : 0.005) * all);
        // (A strip narrower than a tooth has no way to lie right: next to nothing of the outside.)
        GIANT_CHECK(folded < 3e-3 * outside);
    }
    // Glass, wood and metal keep their clean cuts.
    CutResult pane = cut_mesh(cases[0].mesh, {}, k_inside, BreakStyle::shards, 12, 0, 1);
    const usize was = pane.pieces[0].mesh.indices.size();
    Roughen(cases[0].mesh, BreakStyle::shards).apply(pane.pieces[0].mesh, pane.pieces[0].triangle_materials, k_inside);
    GIANT_CHECK(pane.pieces[0].mesh.indices.size() == was);
}
