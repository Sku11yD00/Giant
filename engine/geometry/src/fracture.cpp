#include "giant/geometry/fracture.h"

#include "giant/core/jobs.h"
#include "giant/geometry/breakable.h"
#include "giant/geometry/chop.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <tuple>
#include <unordered_map>

namespace giant::geometry {

namespace {

// A small, fixed random source (the same seed, the same pieces on every machine).
struct Random {
    u64 state;
    explicit Random(u64 seed) : state(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) {}
    u32 next() {
        state += 0x9E3779B97F4A7C15ull;
        u64 z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return static_cast<u32>((z ^ (z >> 31)) >> 32);
    }
    float unit() { return static_cast<float>(next() >> 8) * (1.0f / 16777216.0f); } // [0, 1)
};

struct Bounds {
    Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    Vec3 high{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    void add(const Vec3& p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    bool empty() const { return low.x > high.x; }
    Vec3 size() const { return empty() ? Vec3{} : high - low; }
};

Bounds bounds_of(const TriangleMesh& mesh) {
    Bounds b;
    for (const u32 i : mesh.indices)
        if (i < mesh.vertices.size()) b.add(mesh.vertices[i].position);
    return b;
}

Vec3 scaled(const Vec3& p, const Vec3& s) { return {p.x * s.x, p.y * s.y, p.z * s.z}; }

// --- Closing a cut: the loops a plane left, as faces ---------------------------------------

struct Point2 {
    float x = 0.0f, y = 0.0f;
};

float cross2(const Point2& o, const Point2& a, const Point2& b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

float signed_area(const std::vector<Point2>& pts, const std::vector<u32>& loop) {
    float area = 0.0f;
    for (usize k = 0; k < loop.size(); ++k) {
        const Point2& a = pts[loop[k]];
        const Point2& b = pts[loop[(k + 1) % loop.size()]];
        area += a.x * b.y - b.x * a.y;
    }
    return area * 0.5f;
}

bool inside_loop(const std::vector<Point2>& pts, const std::vector<u32>& loop, const Point2& p) {
    bool in = false;
    for (usize k = 0, l = loop.size() - 1; k < loop.size(); l = k++) {
        const Point2& a = pts[loop[k]];
        const Point2& b = pts[loop[l]];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

bool same(const Point2& a, const Point2& b) { return a.x == b.x && a.y == b.y; }

// Strictly inside the counter-clockwise triangle abc.
bool in_triangle(const Point2& a, const Point2& b, const Point2& c, const Point2& p) {
    return cross2(a, b, p) > 0.0f && cross2(b, c, p) > 0.0f && cross2(c, a, p) > 0.0f;
}

// Joins a hole (clockwise) into a counter-clockwise outline by a bridge from the hole's rightmost
// point to a point of the outline it can see (Eberly, "Triangulation by ear clipping").
void bridge(const std::vector<Point2>& pts, std::vector<u32>& outline, const std::vector<u32>& hole) {
    usize m = 0;
    for (usize k = 1; k < hole.size(); ++k)
        if (pts[hole[k]].x > pts[hole[m]].x) m = k;
    const Point2 mp = pts[hole[m]];
    float best_x = std::numeric_limits<float>::max();
    usize seen = outline.size();
    for (usize k = 0; k < outline.size(); ++k) {
        const Point2& a = pts[outline[k]];
        const Point2& b = pts[outline[(k + 1) % outline.size()]];
        if ((a.y > mp.y) == (b.y > mp.y) && !(a.y == mp.y || b.y == mp.y)) continue;
        if (a.y == b.y) continue;
        const float t = (mp.y - a.y) / (b.y - a.y);
        if (t < 0.0f || t > 1.0f) continue;
        const float x = a.x + (b.x - a.x) * t;
        if (x < mp.x || x >= best_x) continue;
        best_x = x;
        seen = a.x > b.x ? k : (k + 1) % outline.size();
    }
    if (seen == outline.size()) { // nothing to its right (a hole touching its outline): the nearest point
        float best = std::numeric_limits<float>::max();
        for (usize k = 0; k < outline.size(); ++k) {
            const Point2& p = pts[outline[k]];
            const float d = (p.x - mp.x) * (p.x - mp.x) + (p.y - mp.y) * (p.y - mp.y);
            if (d < best) best = d, seen = k;
        }
    } else {
        // A point of the outline inside the triangle (m, hit, seen) would hide `seen`: take the
        // one nearest the ray's angle instead.
        const Point2 hit{best_x, mp.y};
        const Point2 p = pts[outline[seen]];
        float best_angle = std::numeric_limits<float>::max();
        for (usize k = 0; k < outline.size(); ++k) {
            const Point2& q = pts[outline[k]];
            if (k == seen || same(q, p) || q.x < mp.x) continue;
            const bool ccw = cross2(mp, hit, p) > 0.0f;
            const bool in = ccw ? in_triangle(mp, hit, p, q) : in_triangle(mp, p, hit, q);
            if (!in) continue;
            // (The slope stands for the angle: q is never left of m, and it is the same on every machine.)
            const float angle = q.x > mp.x ? std::abs(q.y - mp.y) / (q.x - mp.x) : std::numeric_limits<float>::max();
            if (angle < best_angle) best_angle = angle, seen = k;
        }
    }
    std::vector<u32> joined;
    joined.reserve(outline.size() + hole.size() + 2);
    joined.insert(joined.end(), outline.begin(), outline.begin() + static_cast<std::ptrdiff_t>(seen) + 1);
    for (usize k = 0; k <= hole.size(); ++k) joined.push_back(hole[(m + k) % hole.size()]);
    joined.push_back(outline[seen]);
    joined.insert(joined.end(), outline.begin() + static_cast<std::ptrdiff_t>(seen) + 1, outline.end());
    outline = std::move(joined);
}

// Ear clipping of a counter-clockwise outline (holes already bridged in): triangles of `pts`.
// Only a reflex corner can lie inside an ear, so only those are looked at (a cell's cut faces
// are mostly convex).
void clip_ears(const std::vector<Point2>& pts, const std::vector<u32>& outline, std::vector<std::array<u32, 3>>& out) {
    const usize n = outline.size();
    if (n < 3) return;
    std::vector<u32> prev(n), next(n);
    for (usize k = 0; k < n; ++k) {
        prev[k] = static_cast<u32>((k + n - 1) % n);
        next[k] = static_cast<u32>((k + 1) % n);
    }
    const auto p = [&](u32 k) -> const Point2& { return pts[outline[k]]; };
    const auto bend = [&](u32 k) { return cross2(p(prev[k]), p(k), p(next[k])); };
    std::vector<u8> gone(n, 0), reflex(n, 0), listed(n, 0);
    // The reflex corners by place, in squares: an outline of thousands of teeth looks only at
    // those near each ear.
    Point2 low = p(0), high = p(0);
    for (u32 k = 1; k < n; ++k) {
        low = {std::min(low.x, p(k).x), std::min(low.y, p(k).y)};
        high = {std::max(high.x, p(k).x), std::max(high.y, p(k).y)};
    }
    const u32 side = n < 48 ? 1u : static_cast<u32>(std::clamp(std::sqrt(static_cast<float>(n) * 0.5f), 4.0f, 256.0f));
    const float per_x = static_cast<float>(side) / std::max(high.x - low.x, 1e-20f), per_y = static_cast<float>(side) / std::max(high.y - low.y, 1e-20f);
    const auto square = [&](float v, float from, float per) { return static_cast<u32>(std::clamp((v - from) * per, 0.0f, static_cast<float>(side - 1))); };
    std::vector<std::vector<u32>> squares(static_cast<usize>(side) * side);
    const auto look = [&](u32 k) {
        reflex[k] = bend(k) <= 0.0f;
        if (reflex[k] && !listed[k]) {
            listed[k] = 1;
            squares[static_cast<usize>(square(p(k).y, low.y, per_y)) * side + square(p(k).x, low.x, per_x)].push_back(k);
        }
    };
    for (u32 k = 0; k < n; ++k) look(k);
    const auto ear = [&](u32 k) {
        if (reflex[k]) return false;
        const u32 a = prev[k], c = next[k];
        const u32 x0 = square(std::min({p(a).x, p(k).x, p(c).x}), low.x, per_x), x1 = square(std::max({p(a).x, p(k).x, p(c).x}), low.x, per_x);
        const u32 y0 = square(std::min({p(a).y, p(k).y, p(c).y}), low.y, per_y), y1 = square(std::max({p(a).y, p(k).y, p(c).y}), low.y, per_y);
        for (u32 y = y0; y <= y1; ++y)
            for (u32 x = x0; x <= x1; ++x) {
                std::vector<u32>& here = squares[static_cast<usize>(y) * side + x];
                for (usize i = 0; i < here.size();) {
                    const u32 q = here[i];
                    if (gone[q] || !reflex[q]) { // no longer one
                        listed[q] = 0;
                        here[i] = here.back();
                        here.pop_back();
                        continue;
                    }
                    ++i;
                    if (q == a || q == k || q == c) continue;
                    const Point2& r = p(q);
                    if (same(r, p(a)) || same(r, p(k)) || same(r, p(c))) continue;
                    if (in_triangle(p(a), p(k), p(c), r)) return false;
                }
            }
        return true;
    };
    const auto cut = [&](u32 k) {
        out.push_back({outline[prev[k]], outline[k], outline[next[k]]});
        gone[k] = 1;
        next[prev[k]] = next[k];
        prev[next[k]] = prev[k];
        look(prev[k]);
        look(next[k]);
    };
    usize left = n;
    u32 k = 0;
    usize tried = 0;
    while (left > 3) {
        if (ear(k)) {
            const u32 after = next[k];
            cut(k);
            --left;
            tried = 0;
            k = after;
            continue;
        }
        k = next[k];
        if (++tried > left) {
            // None found: corners in a straight run (to rounding) hide every ear. Cut the
            // straightest corner: a triangle of next to no area that keeps the face closed.
            float straightest = std::numeric_limits<float>::max();
            u32 pick = k;
            u32 q = k;
            for (usize s = 0; s < left; ++s, q = next[q]) {
                const Point2 &a = p(prev[q]), &b = p(q), &c = p(next[q]);
                const float ab = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y);
                const float bc = (c.x - b.x) * (c.x - b.x) + (c.y - b.y) * (c.y - b.y);
                const float straight = std::abs(cross2(a, b, c)) / std::max(std::sqrt(ab) * std::sqrt(bc), 1e-30f);
                if (straight < straightest) straightest = straight, pick = q;
            }
            const u32 after = next[pick];
            cut(pick);
            --left;
            tried = 0;
            k = after;
        }
    }
    out.push_back({outline[prev[k]], outline[k], outline[next[k]]});
}

struct BitsKey {
    u32 x, y, z;
    bool operator==(const BitsKey&) const = default;
};
struct BitsHash {
    usize operator()(const BitsKey& k) const { return (static_cast<usize>(k.x) * 73856093u) ^ (static_cast<usize>(k.y) * 19349663u) ^ (static_cast<usize>(k.z) * 83492791u); }
};
struct EdgeKey {
    BitsKey a, b;
    bool operator==(const EdgeKey&) const = default;
};
struct EdgeHash {
    usize operator()(const EdgeKey& k) const { return BitsHash{}(k.a) * 31u + BitsHash{}(k.b); }
};
BitsKey bits(const Vec3& p) {
    BitsKey k{};
    std::memcpy(&k.x, &p.x, 4);
    std::memcpy(&k.y, &p.y, 4);
    std::memcpy(&k.z, &p.z, 4);
    return k;
}

// Joins segments (by where their ends are, as a mesh splits its vertices at seams) head to tail
// into closed loops, each the way its segments go: a cut through a closed surface wound one way
// leaves as many segments into every corner as out of it, so they always close, whatever solids
// overlap or touch there. Through a surface with a hole a chain does not: it is closed straight
// across where that gap is small beside it. Returns how many did not close of themselves.
u32 chain(const std::vector<std::array<Vec3, 2>>& segments, std::vector<std::vector<Vec3>>& loops) {
    std::unordered_map<BitsKey, u32, BitsHash> place;
    std::vector<Vec3> corners;
    std::vector<std::array<u32, 2>> links;
    links.reserve(segments.size());
    for (const auto& e : segments) {
        u32 ends[2];
        for (usize s = 0; s < 2; ++s) {
            const auto [it, added] = place.emplace(bits(e[s]), static_cast<u32>(corners.size()));
            if (added) corners.push_back(e[s]);
            ends[s] = it->second;
        }
        if (ends[0] != ends[1]) links.push_back({ends[0], ends[1]});
    }
    std::vector<std::vector<u32>> leaving(corners.size());
    std::vector<i32> more_out(corners.size(), 0);
    for (u32 l = 0; l < links.size(); ++l) {
        leaving[links[l][0]].push_back(l);
        ++more_out[links[l][0]];
        --more_out[links[l][1]];
    }
    std::vector<u8> used(links.size(), 0);
    std::vector<u32> next(corners.size(), 0); // how far each corner's list is used up
    u32 open = 0;
    // (An open chain from its start, not from its middle: those first.)
    std::vector<u32> order;
    order.reserve(links.size());
    for (u32 l = 0; l < links.size(); ++l)
        if (more_out[links[l][0]] > 0) order.push_back(l);
    for (u32 l = 0; l < links.size(); ++l)
        if (more_out[links[l][0]] <= 0) order.push_back(l);
    for (const u32 l : order) {
        if (used[l]) continue;
        used[l] = 1;
        std::vector<Vec3> loop{corners[links[l][0]]};
        const u32 first = links[l][0];
        u32 at = links[l][1];
        bool closed = false;
        while (true) {
            if (at == first) {
                closed = true;
                break;
            }
            loop.push_back(corners[at]);
            u32 step = ~0u;
            for (u32& t = next[at]; t < leaving[at].size(); ++t)
                if (!used[leaving[at][t]]) {
                    step = leaving[at][t];
                    break;
                }
            if (step == ~0u) break;
            used[step] = 1;
            at = links[step][1];
        }
        if (!closed) {
            ++open;
            float along = 0.0f;
            for (usize k = 1; k < loop.size(); ++k) along += length(loop[k] - loop[k - 1]);
            closed = length(loop.back() - loop.front()) < along * 0.5f;
        }
        if (closed && loop.size() >= 3) loops.push_back(std::move(loop));
    }
    return open;
}

constexpr u32 k_surface = ~0u;

// A piece being cut: its triangles' materials, and which cut each closes (or k_surface for
// the mesh's own surface).
struct Work {
    TriangleMesh mesh;
    std::vector<u16> materials;
    std::vector<u32> faces;
    std::vector<Vec3> cuts; // each cut's normal, toward the piece
    bool open = false;      // a cut left it open (its surface had a hole there)
};

// Faces closing `loops` (corners on a plane) looking away from `normal`, appended to the piece
// as cut `face`, material `inside`.
void fill(Work& work, const std::vector<std::vector<Vec3>>& loops_at, const Vec3& normal, u16 inside, u32 face) {
    // The face looks away from the kept side: (u, v, -normal) right-handed.
    const Vec3 w = normalize_or_zero(-normal);
    const Vec3 any = std::abs(w.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 u = normalize_or_zero(cross(any, w));
    const Vec3 v = cross(w, u);
    std::vector<Vec3> corners;
    std::vector<std::vector<u32>> loops;
    for (const auto& l : loops_at) {
        std::vector<u32> loop;
        for (const Vec3& c : l) {
            loop.push_back(static_cast<u32>(corners.size()));
            corners.push_back(c);
        }
        loops.push_back(std::move(loop));
    }
    if (corners.empty()) return;
    // (About a corner of the face: far from the origin a small face's area would be lost to rounding.)
    std::vector<Point2> pts(corners.size());
    for (usize k = 0; k < corners.size(); ++k) pts[k] = {dot(corners[k] - corners[0], u), dot(corners[k] - corners[0], v)};

    // A loop's way round says what it is: an outline turns left, a hole right (the surface it was
    // cut from is wound so). Each hole goes with the smallest outline round it. A loop is never
    // turned over: one too thin for its area to be told from rounding (or a hole with no outline)
    // is laid as it is, so the face always meets the surface edge for edge.
    std::vector<float> area(loops.size());
    std::vector<u32> outer(loops.size(), ~0u);
    std::vector<std::array<Point2, 2>> reach(loops.size());
    for (usize a = 0; a < loops.size(); ++a) {
        area[a] = signed_area(pts, loops[a]);
        reach[a] = {pts[loops[a][0]], pts[loops[a][0]]};
        for (const u32 c : loops[a]) {
            reach[a][0] = {std::min(reach[a][0].x, pts[c].x), std::min(reach[a][0].y, pts[c].y)};
            reach[a][1] = {std::max(reach[a][1].x, pts[c].x), std::max(reach[a][1].y, pts[c].y)};
        }
    }
    for (usize a = 0; a < loops.size(); ++a) {
        if (area[a] >= 0.0f) continue;
        const Point2 p = pts[loops[a][0]];
        for (usize b = 0; b < loops.size(); ++b) {
            if (area[b] <= -area[a] || (outer[a] != ~0u && area[b] >= area[outer[a]])) continue;
            if (p.x < reach[b][0].x || p.x > reach[b][1].x || p.y < reach[b][0].y || p.y > reach[b][1].y) continue;
            if (inside_loop(pts, loops[b], p)) outer[a] = static_cast<u32>(b);
        }
    }
    std::vector<float> right(loops.size(), -std::numeric_limits<float>::max());
    for (usize a = 0; a < loops.size(); ++a)
        for (const u32 c : loops[a]) right[a] = std::max(right[a], pts[c].x);
    std::vector<std::array<u32, 3>> triangles;
    std::vector<std::vector<u32>> holes(loops.size());
    for (usize b = 0; b < loops.size(); ++b)
        if (outer[b] != ~0u) holes[outer[b]].push_back(static_cast<u32>(b));
    for (usize a = 0; a < loops.size(); ++a) {
        if (outer[a] != ~0u) continue;
        std::vector<u32> outline = loops[a];
        std::sort(holes[a].begin(), holes[a].end(), [&](u32 x, u32 y) { return right[x] > right[y] || (right[x] == right[y] && x < y); });
        for (const u32 b : holes[a]) bridge(pts, outline, loops[b]);
        clip_ears(pts, outline, triangles);
    }

    // New corners for the face: its own normal, texture laid flat on it (a metre a repeat).
    const u32 base = static_cast<u32>(work.mesh.vertices.size());
    for (usize k = 0; k < corners.size(); ++k) {
        Vertex vx;
        vx.position = corners[k];
        vx.normal = w;
        vx.uv = {dot(corners[k], u), -dot(corners[k], v)};
        vx.tangent = u;
        vx.bitangent_sign = 1.0f;
        work.mesh.vertices.push_back(vx);
    }
    for (const auto& t : triangles) {
        // (A triangle of no area along a straight run of corners is kept: it joins the run's
        // edges to the long edge beside it, so the piece stays closed.)
        work.mesh.indices.push_back(base + t[0]);
        work.mesh.indices.push_back(base + t[1]);
        work.mesh.indices.push_back(base + t[2]);
        work.materials.push_back(inside);
        work.faces.push_back(face);
    }
}

// Each cut face laid again from its outline, leaving out the corners an earlier face's
// triangles put along a straight edge where two cuts meet. (Without this every cut adds a
// corner where it crosses each triangle of every face before it, and the faces grow without
// end.) A corner is left out only where every face that has it runs straight through it and
// the piece's own surface does not have it, so faces still meet corner to corner.
void tidy(Work& work, u16 inside) {
    const TriangleMesh& m = work.mesh;
    // Corners of cut faces by place: each such vertex's place id. (Only these: the surface can be
    // far larger, and is only looked up.)
    const usize vertex_count = m.vertices.size();
    const usize triangles = work.faces.size();
    const auto key = [&](u32 v) {
        const BitsKey k = bits(m.vertices[v].position);
        return std::tuple<u32, u32, u32>{k.x, k.y, k.z};
    };
    std::vector<std::pair<std::tuple<u32, u32, u32>, u32>> on_faces;
    std::vector<u8> listed(vertex_count, 0);
    for (usize t = 0; t < triangles; ++t)
        if (work.faces[t] != k_surface)
            for (usize k = 0; k < 3; ++k) {
                const u32 v = m.indices[t * 3 + k];
                if (!listed[v]) listed[v] = 1, on_faces.emplace_back(key(v), v);
            }
    if (on_faces.empty()) return;
    std::sort(on_faces.begin(), on_faces.end());
    std::vector<u32> place(vertex_count, ~0u);
    std::vector<u32> first; // a vertex at each place
    std::vector<std::tuple<u32, u32, u32>> places;
    for (usize k = 0; k < on_faces.size(); ++k) {
        if (k == 0 || on_faces[k - 1].first != on_faces[k].first) {
            first.push_back(on_faces[k].second);
            places.push_back(on_faces[k].first);
        }
        place[on_faces[k].second] = static_cast<u32>(first.size() - 1);
    }
    std::vector<u8> keep(first.size(), 0), straight(first.size(), 0);
    for (usize t = 0; t < triangles; ++t)
        if (work.faces[t] == k_surface)
            for (usize k = 0; k < 3; ++k) {
                const auto at = key(m.indices[t * 3 + k]);
                const auto it = std::lower_bound(places.begin(), places.end(), at);
                if (it != places.end() && *it == at) keep[static_cast<usize>(it - places.begin())] = 1;
            }

    // Every cut face's edges, by face then place: an outline edge is one with no edge back.
    struct Edge {
        u32 face, from, to;
        auto operator<=>(const Edge&) const = default;
    };
    std::vector<Edge> edges;
    for (usize t = 0; t < triangles; ++t) {
        if (work.faces[t] == k_surface || work.faces[t] >= work.cuts.size()) continue;
        for (usize k = 0; k < 3; ++k) {
            const u32 a = place[m.indices[t * 3 + k]], b = place[m.indices[t * 3 + (k + 1) % 3]];
            if (a != b) edges.push_back({work.faces[t], a, b});
        }
    }
    if (edges.empty()) return;
    std::sort(edges.begin(), edges.end());
    const auto count = [&](const Edge& e) {
        const auto [lo, hi] = std::equal_range(edges.begin(), edges.end(), e);
        return static_cast<usize>(hi - lo);
    };
    std::vector<Edge> outline; // sorted by face, then from
    for (usize k = 0; k < edges.size();) {
        usize n = 1;
        while (k + n < edges.size() && edges[k + n] == edges[k]) ++n;
        const usize back = count({edges[k].face, edges[k].to, edges[k].from});
        for (usize extra = back; extra < n; ++extra) outline.push_back(edges[k]);
        k += n;
    }

    // Each face's outline as loops; a face whose outline is not plain keeps its corners.
    std::vector<std::vector<std::vector<u32>>> loops_of(work.cuts.size());
    std::vector<u8> plain(work.cuts.size(), 0);
    for (usize k = 0; k < outline.size();) {
        const u32 f = outline[k].face;
        usize end = k;
        while (end < outline.size() && outline[end].face == f) ++end;
        bool ok = true;
        for (usize q = k + 1; q < end; ++q)
            if (outline[q].from == outline[q - 1].from) ok = false; // two ways on from one corner
        std::vector<u8> used(end - k, 0);
        const auto onward = [&](u32 from) -> usize {
            const auto it = std::lower_bound(outline.begin() + static_cast<std::ptrdiff_t>(k), outline.begin() + static_cast<std::ptrdiff_t>(end),
                                             Edge{f, from, 0});
            return it != outline.begin() + static_cast<std::ptrdiff_t>(end) && it->from == from ? static_cast<usize>(it - outline.begin()) - k
                                                                                                 : ~usize{0};
        };
        for (usize q = 0; ok && q < end - k; ++q) {
            if (used[q]) continue;
            std::vector<u32> loop;
            usize at = q;
            while (at != ~usize{0} && !used[at]) {
                used[at] = 1;
                loop.push_back(outline[k + at].from);
                at = onward(outline[k + at].to);
            }
            if (at != q) ok = false;
            else loops_of[f].push_back(std::move(loop));
        }
        if (ok) {
            plain[f] = 1;
            for (const auto& loop : loops_of[f])
                for (usize c = 0; c < loop.size(); ++c) {
                    const Vec3& a = m.vertices[first[loop[(c + loop.size() - 1) % loop.size()]]].position;
                    const Vec3& b = m.vertices[first[loop[c]]].position;
                    const Vec3& d = m.vertices[first[loop[(c + 1) % loop.size()]]].position;
                    const float ab = length(b - a), bd = length(d - b);
                    const bool runs = loop.size() > 3 && length(cross(b - a, d - b)) <= 1e-5f * ab * bd && dot(b - a, d - b) > 0.0f;
                    (runs ? straight : keep)[loop[c]] = 1;
                }
        } else {
            for (usize q = k; q < end; ++q) keep[outline[q].from] = keep[outline[q].to] = 1;
            loops_of[f].clear();
        }
        k = end;
    }
    // A face not plain keeps every corner its triangles have.
    for (usize t = 0; t < triangles; ++t)
        if (work.faces[t] != k_surface && work.faces[t] < plain.size() && !plain[work.faces[t]])
            for (usize k = 0; k < 3; ++k) keep[place[m.indices[t * 3 + k]]] = 1;

    std::vector<u8> again(work.cuts.size(), 0);
    std::vector<std::vector<std::vector<Vec3>>> laid(work.cuts.size());
    for (u32 f = 0; f < work.cuts.size(); ++f) {
        if (!plain[f]) continue;
        usize removed = 0;
        for (const auto& loop : loops_of[f]) {
            std::vector<Vec3> left;
            for (const u32 c : loop) {
                if (straight[c] && !keep[c])
                    ++removed;
                else
                    left.push_back(m.vertices[first[c]].position);
            }
            if (left.size() >= 3) laid[f].push_back(std::move(left));
        }
        again[f] = removed > 0;
    }
    if (std::find(again.begin(), again.end(), u8{1}) == again.end()) return;
    Work kept;
    kept.cuts = std::move(work.cuts);
    kept.open = work.open;
    std::vector<u32> remap(vertex_count, ~0u);
    for (usize t = 0; t < triangles; ++t) {
        if (work.faces[t] != k_surface && work.faces[t] < again.size() && again[work.faces[t]]) continue;
        for (usize k = 0; k < 3; ++k) {
            const u32 v = m.indices[t * 3 + k];
            if (remap[v] == ~0u) {
                remap[v] = static_cast<u32>(kept.mesh.vertices.size());
                kept.mesh.vertices.push_back(m.vertices[v]);
            }
            kept.mesh.indices.push_back(remap[v]);
        }
        kept.materials.push_back(work.materials[t]);
        kept.faces.push_back(work.faces[t]);
    }
    for (u32 f = 0; f < again.size(); ++f)
        if (again[f]) fill(kept, laid[f], kept.cuts[f], inside, f);
    work = std::move(kept);
}

// --- Seeds and cells -----------------------------------------------------------------------

// The space cells are made in: distances scaled per axis.
Vec3 style_scale(BreakStyle style, const Vec3& size) {
    switch (style) {
    case BreakStyle::courses: return {1.0f, 2.2f, 1.0f};
    case BreakStyle::grain: {
        // Long along the mesh's longest side (a trunk, a pole, a plank).
        if (size.y >= size.x && size.y >= size.z) return {1.0f, 0.25f, 1.0f};
        if (size.x >= size.z) return {0.25f, 1.0f, 1.0f};
        return {1.0f, 1.0f, 0.25f};
    }
    default: return {1.0f, 1.0f, 1.0f};
    }
}

// How a pole, a beam or a plank is cut (longer than k_slender times it is wide): in strands side by
// side along it, each in lengths that end at other heights than its neighbours'. Broken across
// anywhere, some strands reach past the break and some fall short of it: a splintered end.
struct Strands {
    std::vector<Vec3> seeds; // (empty: not such a thing)
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// The bounds, on the two axes across `along`, of what a plane at `at` on it meets of the mesh; false: nothing.
bool section_of(const TriangleMesh& mesh, int along, float at, Bounds& out) {
    const auto on = [along](const Vec3& v) { return along == 0 ? v.x : along == 1 ? v.y : v.z; };
    bool any = false;
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        for (usize e = 0; e < 3; ++e) {
            const Vec3& p = mesh.vertices[mesh.indices[t + e]].position;
            const Vec3& q = mesh.vertices[mesh.indices[t + (e + 1) % 3]].position;
            const float lo = on(p), hi = on(q);
            if ((lo < at) == (hi < at)) continue;
            const Vec3 c = p + (q - p) * ((at - lo) / (hi - lo));
            if (!any) out.low = out.high = c;
            any = true;
            out.low = {std::min(out.low.x, c.x), std::min(out.low.y, c.y), std::min(out.low.z, c.z)};
            out.high = {std::max(out.high.x, c.x), std::max(out.high.y, c.y), std::max(out.high.z, c.z)};
        }
    }
    return any;
}

Strands strands_for(const TriangleMesh& mesh, u32 count, Random& random) {
    const Bounds box = bounds_of(mesh);
    constexpr float k_slender = 4.0f;
    constexpr float k_least_long = 4.0f; // a length, in strands' widths, at the least
    const Vec3 size = box.size();
    const auto part = [](Vec3& v, int axis) -> float& { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; };
    Vec3 sides = size;
    int along = size.y >= size.x && size.y >= size.z ? 1 : size.x >= size.z ? 0 : 2;
    int a = (along + 1) % 3, b = (along + 2) % 3;
    if (part(sides, b) > part(sides, a)) std::swap(a, b);
    const float length_of = part(sides, along);
    Vec3 low = box.low;
    Strands out;
    if (count < 2 || !(part(sides, b) > 0.0f) || length_of < k_slender * part(sides, a)) return out;
    // How wide it is along it, and where: it may lean, bow or taper (the box says nothing of that).
    constexpr usize k_sections = 24;
    std::vector<Bounds> sections(k_sections);
    std::vector<float> widths, depths;
    for (usize k = 0; k < k_sections; ++k) {
        const float at = part(low, along) + (static_cast<float>(k) + 0.5f) / static_cast<float>(k_sections) * length_of;
        if (!section_of(mesh, along, at, sections[k])) return out;
        Vec3 across_it = sections[k].size();
        widths.push_back(part(across_it, a));
        depths.push_back(part(across_it, b));
    }
    const auto median = [](std::vector<float> v) {
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
        return v[v.size() / 2];
    };
    const float wide = median(widths), thick = median(depths);
    if (!(thick > 0.0f) || !(wide > 0.0f)) return out;
    // (Branches, arms: not one pole.)
    if (static_cast<usize>(std::count_if(widths.begin(), widths.end(), [&](float w) { return w > 1.6f * wide; })) > k_sections / 6) return out;
    if (static_cast<usize>(std::count_if(depths.begin(), depths.end(), [&](float w) { return w > 1.6f * thick; })) > k_sections / 6) return out;
    // (No more strands than pieces wanted: a match has two.)
    const u32 across = std::min(count, std::clamp(static_cast<u32>(std::lround(wide / std::max(thick * 0.75f, wide / 4.0f))), 2u, 4u));
    const float strand = wide / static_cast<float>(across);
    const u32 deep = thick > 1.5f * strand && 2 * across <= count ? 2u : 1u;
    const u32 strands = across * deep;
    const u32 longest = std::max(1u, static_cast<u32>(length_of / (k_least_long * strand)));
    const u32 lengths = std::min(longest, std::max(1u, (count + strands / 2) / strands));
    const float each = length_of / static_cast<float>(lengths);
    part(out.scale, along) = std::clamp(strand / each, 0.02f, 1.0f);
    // (Neighbours half a length apart, the next a quarter.)
    constexpr std::array<float, 4> k_staggered{0.0f, 0.5f, 0.25f, 0.75f};
    for (u32 s = 0; s < strands; ++s) {
        const u32 x = s % across, z = s / across;
        const float start = k_staggered[(x + 2 * z + (z & 1u)) % 4];
        for (u32 k = 0; k <= lengths; ++k) {
            // Off the strand's middle, another way each length: its ends come out slanting, sharp.
            const float at = (static_cast<float>(k) + start - 0.25f + 0.3f * (random.unit() - 0.5f)) * each;
            const float off_x = 0.6f * (random.unit() - 0.5f), off_z = 0.6f * (random.unit() - 0.5f);
            if (at <= -0.25f * each || at >= length_of + 0.1f * each) continue;
            Bounds here = sections[std::min(k_sections - 1, static_cast<usize>(std::max(at, 0.0f) / length_of * static_cast<float>(k_sections)))];
            const float w = part(here.high, a) - part(here.low, a), d = part(here.high, b) - part(here.low, b);
            Vec3 seed{};
            part(seed, along) = part(low, along) + at;
            part(seed, a) = part(here.low, a) + (static_cast<float>(x) + 0.5f + off_x) * w / static_cast<float>(across);
            part(seed, b) = part(here.low, b) + (static_cast<float>(z) + 0.5f + off_z) * d / static_cast<float>(deep);
            out.seeds.push_back(seed);
        }
    }
    if (out.seeds.size() < 2) out.seeds.clear();
    return out;
}

// Points to grow cells from: on the surface (by area), a little inside it. Shards gather near
// the middle of the mesh, as glass breaks round where it was hit.
std::vector<Vec3> seeds_for(const TriangleMesh& mesh, BreakStyle style, u32 count, Random& random) {
    std::vector<float> running;
    running.reserve(mesh.indices.size() / 3);
    float total = 0.0f;
    Vec3 middle{};
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const Vec3& a = mesh.vertices[mesh.indices[t]].position;
        const Vec3& b = mesh.vertices[mesh.indices[t + 1]].position;
        const Vec3& c = mesh.vertices[mesh.indices[t + 2]].position;
        const float area = 0.5f * length(cross(b - a, c - a));
        total += area;
        middle += (a + b + c) * (area / 3.0f);
        running.push_back(total);
    }
    std::vector<Vec3> seeds;
    if (total <= 0.0f || count == 0) return seeds;
    middle = middle / total;
    const Bounds box = bounds_of(mesh);
    const float reach = std::max(length(box.size()) * 0.5f, 1e-4f);
    const float inset = length(box.size()) * 0.01f;
    seeds.reserve(count);
    for (u32 tries = 0; seeds.size() < count && tries < count * 64; ++tries) {
        const float pick = random.unit() * total;
        const usize t = static_cast<usize>(std::lower_bound(running.begin(), running.end(), pick) - running.begin()) * 3;
        if (t + 2 >= mesh.indices.size()) continue;
        const Vertex& a = mesh.vertices[mesh.indices[t]];
        const Vertex& b = mesh.vertices[mesh.indices[t + 1]];
        const Vertex& c = mesh.vertices[mesh.indices[t + 2]];
        float r1 = random.unit(), r2 = random.unit();
        if (r1 + r2 > 1.0f) r1 = 1.0f - r1, r2 = 1.0f - r2;
        Vec3 p = a.position + (b.position - a.position) * r1 + (c.position - a.position) * r2;
        const Vec3 n = normalize_or_zero(cross(b.position - a.position, c.position - a.position));
        p = p - n * (inset * random.unit());
        if (style == BreakStyle::shards) {
            const float near = 1.0f - std::min(length(p - middle) / reach, 1.0f);
            const float keep = std::max(near * near * 1.4f, 0.06f);
            if (random.unit() > keep) continue;
        }
        bool apart = true;
        for (const Vec3& s : seeds)
            if (length_squared(s - p) < 1e-10f) apart = false;
        if (apart) seeds.push_back(p);
    }
    return seeds;
}

// One cell per seed: `mesh` clipped by the planes half way to the seeds near it (in scaled
// space), each cut closed. Empty cells are left out.
//
// Each cut is closed from the loops its plane leaves, so every clip must see the whole surface
// round the cell (a triangle left out leaves a loop open). To keep that cheap, each cell's shape
// is found first on a box (a few triangles: which planes bound it, and how far it reaches), and
// the mesh is cut down by boxes round groups of cells, halving the group at each step, before a
// cell's own planes cut what is left.
struct Cell {
    TriangleMesh mesh;
    std::vector<u16> materials;
    bool open = false;
};

struct Plane {
    Vec3 point;
    Vec3 normal;
};

// What a cut needs beside the piece: room kept from cut to cut, and the triangles gone through
// so far (a cut asked for that would take minutes stops, the same place on every machine).
struct Bench {
    std::vector<std::array<u32, 2>> edges;
    std::vector<u32> from;
    std::vector<u32> edge_from;
    u64 gone_through = 0;
    u64 most = std::numeric_limits<u64>::max();
    bool spent() const { return gone_through > most; }
};

constexpr usize k_tidy_corners = 32;

// Clips the piece to the side of `plane` its normal points to and closes the cut. False if
// nothing of it was on the other side.
bool cut_by(Work& work, u16 inside, const Plane& plane, Bench& bench) {
    auto& [edges, from, edge_from, gone_through, most] = bench;
    gone_through += work.faces.size();
    bool cuts = false;
    for (const Vertex& v : work.mesh.vertices)
        if (dot(v.position - plane.point, plane.normal) < 0.0f) {
            cuts = true;
            break;
        }
    if (!cuts) return false;
    edges.clear();
    from.clear();
    edge_from.clear();
    TriangleMesh clipped = clip_by_plane(work.mesh, plane.point, plane.normal, &edges, &from, &edge_from);
    // Corners this cut puts on earlier cut faces' triangles: the ones tidy() may take away.
    usize on_faces = 0;
    for (const u32 t : edge_from) on_faces += work.faces[t] != k_surface;
    std::vector<u16> materials(from.size());
    std::vector<u32> faces(from.size());
    for (usize k = 0; k < from.size(); ++k) {
        materials[k] = work.materials[from[k]];
        faces[k] = work.faces[from[k]];
    }
    work.mesh = std::move(clipped);
    work.materials = std::move(materials);
    work.faces = std::move(faces);
    if (work.mesh.indices.empty()) return true;
    std::vector<std::array<Vec3, 2>> segments;
    segments.reserve(edges.size());
    for (const auto& e : edges) segments.push_back({work.mesh.vertices[e[1]].position, work.mesh.vertices[e[0]].position});
    std::vector<std::vector<Vec3>> loops;
    if (chain(segments, loops) > 0) work.open = true;
    // Every face may now carry straight runs of corners (one this cut crossed, and so any face
    // that shares those corners).
    const u32 face = static_cast<u32>(work.cuts.size());
    work.cuts.push_back(plane.normal);
    if (!loops.empty()) fill(work, loops, plane.normal, inside, face);
    // Lay the faces again once a cut has picked up many corners from earlier faces (tidying
    // every cut costs more than it saves); finish() tidies what is left.
    if (on_faces > k_tidy_corners) tidy(work, inside);
    return true;
}

Work start_work(const TriangleMesh& mesh, std::span<const u16> materials) {
    Work w;
    w.mesh = mesh;
    const usize count = mesh.indices.size() / 3;
    w.materials.assign(count, 0);
    for (usize t = 0; t < count && t < materials.size(); ++t) w.materials[t] = materials[t];
    w.faces.assign(count, k_surface);
    return w;
}

// The piece's triangles and the corners they use, nothing else.
Cell finish(Work&& work, u16 inside) {
    tidy(work, inside);
    Cell cell;
    std::vector<u32> remap(work.mesh.vertices.size(), ~0u);
    for (const u32 v : work.mesh.indices) {
        if (remap[v] == ~0u) {
            remap[v] = static_cast<u32>(cell.mesh.vertices.size());
            cell.mesh.vertices.push_back(work.mesh.vertices[v]);
        }
        cell.mesh.indices.push_back(remap[v]);
    }
    cell.materials = std::move(work.materials);
    cell.open = work.open;
    return cell;
}

void box_planes(const Bounds& b, Plane out[6]) {
    out[0] = {b.low, {1.0f, 0.0f, 0.0f}};
    out[1] = {b.low, {0.0f, 1.0f, 0.0f}};
    out[2] = {b.low, {0.0f, 0.0f, 1.0f}};
    out[3] = {b.high, {-1.0f, 0.0f, 0.0f}};
    out[4] = {b.high, {0.0f, -1.0f, 0.0f}};
    out[5] = {b.high, {0.0f, 0.0f, -1.0f}};
}

Bounds grown(Bounds b, float by) {
    b.low = b.low - Vec3{by, by, by};
    b.high = b.high + Vec3{by, by, by};
    return b;
}

struct CellPlan {
    std::vector<Plane> planes; // the planes that bound the cell
    Bounds box;                // round the cell (within the mesh's box)
};

std::vector<CellPlan> plan_cells(const Bounds& whole, const std::vector<Vec3>& seeds, const Vec3& scale) {
    const usize count = seeds.size();
    std::vector<Vec3> at(count);
    for (usize i = 0; i < count; ++i) at[i] = scaled(seeds[i], scale);
    const Vec3 square{scale.x * scale.x, scale.y * scale.y, scale.z * scale.z};
    TriangleMesh block = make_cube();
    const Vec3 size = whole.size();
    for (Vertex& v : block.vertices)
        v.position = {whole.low.x + (v.position.x + 0.5f) * size.x, whole.low.y + (v.position.y + 0.5f) * size.y,
                      whole.low.z + (v.position.z + 0.5f) * size.z};
    std::vector<CellPlan> plans(count);
    std::vector<u32> order(count);
    Bench bench;
    for (usize i = 0; i < count; ++i) {
        Work shape = start_work(block, {});
        std::iota(order.begin(), order.end(), 0u);
        std::sort(order.begin(), order.end(), [&](u32 x, u32 y) {
            const float dx = length_squared(at[x] - at[i]), dy = length_squared(at[y] - at[i]);
            return dx < dy || (dx == dy && x < y);
        });
        const auto reach = [&] {
            float r = 0.0f;
            for (const Vertex& v : shape.mesh.vertices) r = std::max(r, length_squared(scaled(v.position, scale) - at[i]));
            return std::sqrt(r);
        };
        float far = reach();
        for (const u32 j : order) {
            if (j == i) continue;
            if (length(at[j] - at[i]) * 0.5f > far) break; // no further seed's plane reaches the cell
            const Plane plane{(seeds[i] + seeds[j]) * 0.5f, scaled(seeds[i] - seeds[j], square)};
            if (length_squared(plane.normal) <= 0.0f) continue;
            if (!cut_by(shape, 0, plane, bench)) continue;
            plans[i].planes.push_back(plane);
            if (shape.mesh.indices.empty()) break;
            far = reach();
        }
        for (const u32 v : shape.mesh.indices) plans[i].box.add(shape.mesh.vertices[v].position);
    }
    return plans;
}

constexpr usize k_direct_cells = 4;
constexpr usize k_direct_triangles = 256;

struct Cutter {
    const std::vector<CellPlan>& plans;
    u16 inside;
    float slack;
    std::vector<Cell>& cells; // one per seed
    Bench& bench;

    void run(Work work, std::vector<u32> group) {
        Bounds box;
        for (const u32 i : group)
            if (!plans[i].box.empty()) box.add(plans[i].box.low), box.add(plans[i].box.high);
        if (box.empty()) return;
        Plane sides[6];
        box_planes(grown(box, slack), sides);
        for (const Plane& p : sides) {
            cut_by(work, inside, p, bench);
            if (work.mesh.indices.empty() || bench.spent()) return;
        }
        // A few cells, or a mesh cut small: each cell from here by its own planes (boxes
        // round fewer cells cost more cuts than they save).
        if (group.size() <= k_direct_cells || work.mesh.indices.size() / 3 < k_direct_triangles * group.size()) {
            for (const u32 i : group) {
                Work cell = work;
                for (const Plane& p : plans[i].planes) {
                    cut_by(cell, inside, p, bench);
                    if (cell.mesh.indices.empty()) break;
                }
                if (bench.spent()) return;
                if (!cell.mesh.indices.empty()) cells[i] = finish(std::move(cell), inside);
            }
            return;
        }
        const Vec3 size = box.size();
        const auto middle = [&](u32 i) {
            const Vec3 m = (plans[i].box.low + plans[i].box.high) * 0.5f;
            return size.x >= size.y && size.x >= size.z ? m.x : size.y >= size.z ? m.y : m.z;
        };
        std::sort(group.begin(), group.end(), [&](u32 x, u32 y) { return middle(x) < middle(y) || (middle(x) == middle(y) && x < y); });
        const usize half = group.size() / 2;
        std::vector<u32> low(group.begin(), group.begin() + static_cast<std::ptrdiff_t>(half));
        std::vector<u32> high(group.begin() + static_cast<std::ptrdiff_t>(half), group.end());
        run(work, std::move(low));
        run(std::move(work), std::move(high));
    }
};

// --- Solids apart from each other -----------------------------------------------------------

// Which body each triangle belongs to (the corners it shares, by place, with the others), and
// how many there are.
u32 bodies_of(const TriangleMesh& mesh, std::vector<u32>& body) {
    std::unordered_map<BitsKey, u32, BitsHash> place;
    std::vector<u32> up;
    const auto root = [&](u32 k) {
        while (up[k] != k) k = up[k] = up[up[k]];
        return k;
    };
    std::vector<u32> at(mesh.vertices.size(), ~0u);
    for (const u32 v : mesh.indices) {
        if (at[v] != ~0u) continue;
        const auto [it, added] = place.emplace(bits(mesh.vertices[v].position), static_cast<u32>(up.size()));
        if (added) up.push_back(it->second);
        at[v] = it->second;
    }
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const u32 a = root(at[mesh.indices[t]]);
        for (usize k = 1; k < 3; ++k) up[root(at[mesh.indices[t + k]])] = a;
    }
    std::vector<u32> number(up.size(), ~0u);
    u32 count = 0;
    body.resize(mesh.indices.size() / 3);
    for (usize t = 0; t < body.size(); ++t) {
        u32& n = number[root(at[mesh.indices[t * 3]])];
        if (n == ~0u) n = count++;
        body[t] = n;
    }
    return count;
}

// The volume a surface closes about `o` (a closed one's, wherever that is: near it, to keep its
// digits; of one open where a plane cut it, the closed one's when `o` is on that plane).
double volume_about(const TriangleMesh& mesh, const Vec3& o) {
    double six = 0.0;
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3)
        six += static_cast<double>(dot(mesh.vertices[mesh.indices[t]].position - o,
                                       cross(mesh.vertices[mesh.indices[t + 1]].position - o, mesh.vertices[mesh.indices[t + 2]].position - o)));
    return six / 6.0;
}

double volume_of(const TriangleMesh& mesh) { return mesh.indices.empty() ? 0.0 : volume_about(mesh, mesh.vertices[mesh.indices[0]].position); }

constexpr u32 k_most_bodies = 512;  // a cell of more bodies than this stays one piece
constexpr double k_body_share = 0.02; // a body smaller than this share of its cell stays with the largest

// A cell that holds things apart from each other (two posts of a fence, a table's leg and its
// top) as a piece each, since they would not move as one. Bodies whose boxes overlap stay
// together: a hollow's inner surface with its outer, parts sunk into each other.
void apart(Cell&& cell, std::vector<Cell>& out, usize most) {
    std::vector<u32> body;
    const u32 count = bodies_of(cell.mesh, body);
    if (count < 2 || count > k_most_bodies || out.size() + 1 >= most) {
        out.push_back(std::move(cell));
        return;
    }
    std::vector<Bounds> box(count);
    for (usize t = 0; t < body.size(); ++t)
        for (usize k = 0; k < 3; ++k) box[body[t]].add(cell.mesh.vertices[cell.mesh.indices[t * 3 + k]].position);
    const float slack = length(bounds_of(cell.mesh).size()) * 1e-3f;
    std::vector<u32> up(count);
    std::iota(up.begin(), up.end(), 0u);
    const auto root = [&](u32 k) {
        while (up[k] != k) k = up[k] = up[up[k]];
        return k;
    };
    for (u32 a = 0; a < count; ++a)
        for (u32 b = a + 1; b < count; ++b) {
            const Vec3 lo{std::max(box[a].low.x, box[b].low.x), std::max(box[a].low.y, box[b].low.y), std::max(box[a].low.z, box[b].low.z)};
            const Vec3 hi{std::min(box[a].high.x, box[b].high.x), std::min(box[a].high.y, box[b].high.y), std::min(box[a].high.z, box[b].high.z)};
            if (hi.x - lo.x > slack && hi.y - lo.y > slack && hi.z - lo.z > slack) up[root(b)] = root(a);
        }
    std::vector<u32> number(count, ~0u);
    std::vector<Cell> parts;
    std::vector<std::vector<u32>> triangles;
    for (usize t = 0; t < body.size(); ++t) {
        u32& n = number[root(body[t])];
        if (n == ~0u) n = static_cast<u32>(triangles.size()), triangles.emplace_back();
        triangles[n].push_back(static_cast<u32>(t));
    }
    if (triangles.size() < 2) {
        out.push_back(std::move(cell));
        return;
    }
    std::vector<double> volume(triangles.size(), 0.0);
    const Vec3 o = cell.mesh.vertices[cell.mesh.indices[0]].position;
    double total = 0.0;
    for (usize n = 0; n < triangles.size(); ++n) {
        for (const u32 t : triangles[n]) {
            const auto at = [&](usize k) { return cell.mesh.vertices[cell.mesh.indices[static_cast<usize>(t) * 3 + k]].position - o; };
            volume[n] += static_cast<double>(dot(at(0), cross(at(1), at(2)))) / 6.0;
        }
        total += std::max(volume[n], 0.0);
    }
    std::vector<u32> order(triangles.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return volume[a] > volume[b] || (volume[a] == volume[b] && a < b); });
    usize pieces = 1;
    while (pieces < order.size() && out.size() + pieces < most && volume[order[pieces]] > total * k_body_share) ++pieces;
    for (usize n = pieces; n < order.size(); ++n) {
        std::vector<u32>& to = triangles[order[0]];
        to.insert(to.end(), triangles[order[n]].begin(), triangles[order[n]].end());
    }
    std::vector<u32> remap(cell.mesh.vertices.size(), ~0u);
    for (usize n = 0; n < pieces; ++n) {
        Cell part;
        part.open = cell.open;
        std::fill(remap.begin(), remap.end(), ~0u);
        for (const u32 t : triangles[order[n]]) {
            for (usize k = 0; k < 3; ++k) {
                const u32 v = cell.mesh.indices[static_cast<usize>(t) * 3 + k];
                if (remap[v] == ~0u) {
                    remap[v] = static_cast<u32>(part.mesh.vertices.size());
                    part.mesh.vertices.push_back(cell.mesh.vertices[v]);
                }
                part.mesh.indices.push_back(remap[v]);
            }
            part.materials.push_back(cell.materials[t]);
        }
        out.push_back(std::move(part));
    }
}

// The cells of `mesh` round `seeds`, at most `most` pieces. False when it would take too long.
bool cells_of(const TriangleMesh& mesh, std::span<const u16> materials, u16 inside, const std::vector<Vec3>& seeds, const Vec3& scale,
              usize most, Bench& bench, std::vector<Cell>& out) {
    const Bounds whole = bounds_of(mesh);
    const float slack = std::max(length(whole.size()) * 1e-4f, 1e-6f);
    const std::vector<CellPlan> plans = plan_cells(grown(whole, slack * 4.0f), seeds, scale);
    std::vector<Cell> cells(seeds.size());
    std::vector<u32> group(seeds.size());
    std::iota(group.begin(), group.end(), 0u);
    Cutter cutter{plans, inside, slack, cells, bench};
    cutter.run(start_work(mesh, materials), std::move(group));
    if (bench.spent()) return false;
    usize left = 0;
    for (const Cell& c : cells) left += !c.mesh.indices.empty();
    for (Cell& c : cells)
        if (!c.mesh.indices.empty()) {
            --left;
            apart(std::move(c), out, std::max(most, out.size() + left + 1) - left);
        }
    return true;
}

// The triangles all the cuts of one mesh go through, at most: about ten seconds of one core.
constexpr u64 k_most_gone_through = 150'000'000;

// Fewer pieces for a small mesh: cells of about 12 cm across at the least (a pane's lie side by
// side both ways across it, the others may run in a row).
u32 fit_count(u32 wanted, const Vec3& size, BreakStyle style) {
    constexpr float k_cell = 0.12f;
    const float across = std::max({size.x, size.y, size.z}), thin = std::min({size.x, size.y, size.z});
    const float between = size.x + size.y + size.z - across - thin;
    const float cells = style == BreakStyle::shards ? across * std::max(between, k_cell) / (k_cell * k_cell) : across / k_cell;
    const u32 most = static_cast<u32>(std::clamp(cells, 0.0f, 1e6f));
    return std::min(wanted, std::max<u32>(most, 2));
}

} // namespace

const char* to_string(BreakStyle style) {
    switch (style) {
    case BreakStyle::chunks: return "chunks";
    case BreakStyle::courses: return "courses";
    case BreakStyle::grain: return "grain";
    case BreakStyle::shards: return "shards";
    case BreakStyle::crumbs: return "crumbs";
    case BreakStyle::few: return "few";
    }
    return "chunks";
}

bool break_style_from_string(std::string_view name, BreakStyle& out) {
    for (const BreakStyle s : {BreakStyle::chunks, BreakStyle::courses, BreakStyle::grain, BreakStyle::shards, BreakStyle::crumbs, BreakStyle::few})
        if (name == to_string(s)) {
            out = s;
            return true;
        }
    return false;
}

void default_cut_counts(BreakStyle style, const Vec3& size, u32& pieces, u32& under) {
    pieces = 24, under = 6;
    switch (style) {
    case BreakStyle::chunks: break;
    case BreakStyle::courses: pieces = 24, under = 4; break;
    case BreakStyle::grain: pieces = 32, under = 4; break;
    case BreakStyle::shards: pieces = 24, under = 0; break;
    case BreakStyle::crumbs: pieces = 40, under = 0; break;
    case BreakStyle::few: pieces = 6, under = 0; return; // (few, whatever its size)
    }
    // (By the outside of its box, slower than that grows: a wall of 4 by 3 m is about 30 m2.)
    constexpr float k_wall = 30.0f;
    const float outside = 2.0f * (std::fabs(size.x * size.y) + std::fabs(size.y * size.z) + std::fabs(size.z * size.x));
    if (outside > k_wall) pieces = static_cast<u32>(std::min(static_cast<float>(pieces) * std::pow(outside / k_wall, 0.75f), static_cast<float>(k_most_cut_pieces)));
}

CutResult cut_mesh(const TriangleMesh& mesh, std::span<const u16> materials, u16 inside, BreakStyle style, u32 pieces, u32 under,
                   u32 seed, JobSystem* jobs) {
    CutResult result;
    if (pieces < 2 || pieces > k_most_cut_pieces) {
        result.error = "pieces must be 2 to " + std::to_string(k_most_cut_pieces);
        return result;
    }
    if (under == 1 || under > k_most_cut_under) {
        result.error = "pieces under each must be 0 or 2 to " + std::to_string(k_most_cut_under);
        return result;
    }
    if (mesh.indices.size() < 3) {
        result.error = "the mesh has no triangles";
        return result;
    }
    if (mesh.indices.size() / 3 > k_most_cut_triangles) {
        result.error = "the mesh has more than " + std::to_string(k_most_cut_triangles) + " triangles: cut it beforehand (docs/breakable-files.md)";
        return result;
    }
    for (const u32 i : mesh.indices)
        if (i >= mesh.vertices.size()) {
            result.error = "the mesh names a vertex it does not have";
            return result;
        }
    for (const Vertex& v : mesh.vertices)
        if (!std::isfinite(v.position.x) || !std::isfinite(v.position.y) || !std::isfinite(v.position.z)) {
            result.error = "the mesh has a corner that is not a number";
            return result;
        }

    // About its middle where it lies far off (a metre's thousandth is lost ten kilometres out),
    // turned out where it is inside out, and with no normal or texture place that is not a number.
    const Bounds box = bounds_of(mesh);
    const Vec3 size = box.size();
    const Vec3 middle = (box.low + box.high) * 0.5f;
    const Vec3 shift = length(middle) > length(size) ? middle : Vec3{};
    TriangleMesh source;
    source.vertices = mesh.vertices;
    source.indices.assign(mesh.indices.begin(), mesh.indices.end() - static_cast<std::ptrdiff_t>(mesh.indices.size() % 3));
    for (Vertex& v : source.vertices) {
        v.position = v.position - shift;
        if (!std::isfinite(v.normal.x + v.normal.y + v.normal.z)) v.normal = {0.0f, 1.0f, 0.0f};
        if (!std::isfinite(v.tangent.x + v.tangent.y + v.tangent.z)) v.tangent = {1.0f, 0.0f, 0.0f};
        if (!std::isfinite(v.uv.u + v.uv.v)) v.uv = {};
    }
    const double volume = volume_of(source);
    const double cube = static_cast<double>(length(size)) * static_cast<double>(length(size)) * static_cast<double>(length(size));
    if (volume < -1e-6 * cube) {
        for (usize t = 0; t + 2 < source.indices.size(); t += 3) std::swap(source.indices[t + 1], source.indices[t + 2]);
        for (Vertex& v : source.vertices) v.normal = -v.normal;
    }

    Random random(seed);
    Strands strands;
    if (style == BreakStyle::grain) strands = strands_for(source, fit_count(pieces, size, style), random);
    const bool stranded = !strands.seeds.empty();
    const std::vector<Vec3> seeds = stranded ? std::move(strands.seeds) : seeds_for(source, style, fit_count(pieces, size, style), random);
    if (seeds.size() < 2) {
        result.error = "the mesh has no surface to cut";
        return result;
    }
    Bench bench;
    bench.most = k_most_gone_through;
    const std::string too_much = "cutting it so fine would take too long (ask for fewer pieces, or cut it beforehand: docs/breakable-files.md)";
    std::vector<Cell> first;
    if (!cells_of(source, materials, inside, seeds, stranded ? strands.scale : style_scale(style, size), std::min(pieces * 3, k_most_cut_pieces), bench, first)) {
        result.error = too_much;
        return result;
    }
    // Each piece's own pieces, each from a random source of its own (so they can be made side by side).
    std::vector<std::vector<Cell>> second(first.size());
    if (under > 0) {
        std::atomic<u64> gone_through{bench.gone_through};
        const auto cut_under = [&](usize begin, usize end) {
            for (usize i = begin; i < end; ++i) {
                const Vec3 piece_size = bounds_of(first[i].mesh).size();
                const u32 count = fit_count(under, piece_size, style);
                if (count < 2) continue;
                Random own((static_cast<u64>(seed) << 32) ^ (i + 1));
                Strands splinters;
                if (style == BreakStyle::grain) splinters = strands_for(first[i].mesh, count, own);
                const bool split = !splinters.seeds.empty();
                const std::vector<Vec3> inner = split ? std::move(splinters.seeds) : seeds_for(first[i].mesh, style, count, own);
                if (inner.size() < 2) continue;
                Bench at;
                at.most = k_most_gone_through / first.size(); // (each its share: which are refused does not hang on which is first)
                std::vector<Cell> made;
                const bool done = cells_of(first[i].mesh, first[i].materials, inside, inner, split ? splinters.scale : style_scale(style, piece_size), k_most_cut_under, at, made);
                gone_through += done ? at.gone_through : k_most_gone_through;
                if (made.size() >= 2) second[i] = std::move(made);
            }
        };
        if (jobs != nullptr)
            jobs->parallel_for(first.size(), 1, cut_under);
        else
            cut_under(0, first.size());
        if (gone_through.load() > k_most_gone_through) {
            result.error = too_much;
            return result;
        }
    }
    const auto add = [&](Cell&& cell, u32 parent, u32 level, usize index) {
        CutPiece p;
        p.parent = parent;
        p.level = level;
        p.index = static_cast<u32>(index);
        p.mesh = std::move(cell.mesh);
        for (Vertex& v : p.mesh.vertices) v.position = v.position + shift;
        p.triangle_materials = std::move(cell.materials);
        result.open_pieces += cell.open;
        result.pieces.push_back(std::move(p));
    };
    for (usize i = 0; i < first.size(); ++i) {
        const u32 parent = static_cast<u32>(result.pieces.size());
        add(std::move(first[i]), k_cut_no_parent, 1, i);
        for (usize k = 0; k < second[i].size(); ++k) add(std::move(second[i][k]), parent, 2, k);
    }
    // (Closed and holding nothing: two sheets back to back.)
    if (result.open_pieces == 0 && std::abs(volume) <= 1e-9 * cube) {
        result.error = "the mesh is flat (no thickness to cut)";
        result.pieces.clear();
        return result;
    }
    if (result.pieces.size() < 2) {
        result.error = "the mesh did not cut into pieces";
        result.pieces.clear();
    }
    return result;
}

namespace {

// The volume of the convex hull of a few points (each added in turn: the faces it sees go, and
// new ones join it to the rim they leave).
double hull_volume(const std::vector<Vec3>& points) {
    const usize n = points.size();
    if (n < 4) return 0.0;
    struct D3 {
        double x, y, z;
    };
    std::vector<D3> p(n);
    double reach = 0.0;
    for (usize i = 0; i < n; ++i) {
        const Vec3 d = points[i] - points[0];
        p[i] = {static_cast<double>(d.x), static_cast<double>(d.y), static_cast<double>(d.z)};
        reach = std::max({reach, std::abs(p[i].x), std::abs(p[i].y), std::abs(p[i].z)});
    }
    if (reach <= 0.0) return 0.0;
    const auto six = [&](u32 a, u32 b, u32 c, u32 d) { // six times the volume of abcd: over zero, d is behind abc
        const double ux = p[a].x - p[d].x, uy = p[a].y - p[d].y, uz = p[a].z - p[d].z;
        const double vx = p[b].x - p[d].x, vy = p[b].y - p[d].y, vz = p[b].z - p[d].z;
        const double wx = p[c].x - p[d].x, wy = p[c].y - p[d].y, wz = p[c].z - p[d].z;
        return ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) + uz * (vx * wy - vy * wx);
    };
    // The first four: the largest found cheaply.
    const auto away = [&](u32 a, u32 b) {
        const double x = p[a].x - p[b].x, y = p[a].y - p[b].y, z = p[a].z - p[b].z;
        return x * x + y * y + z * z;
    };
    u32 i0 = 0, i1 = 0, i2 = 0, i3 = 0;
    double best = 0.0;
    for (u32 k = 0; k < n; ++k)
        if (away(k, i0) > best) best = away(k, i0), i1 = k;
    best = 0.0;
    for (u32 k = 0; k < n; ++k) {
        const double ux = p[i1].x - p[i0].x, uy = p[i1].y - p[i0].y, uz = p[i1].z - p[i0].z;
        const double vx = p[k].x - p[i0].x, vy = p[k].y - p[i0].y, vz = p[k].z - p[i0].z;
        const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
        if (cx * cx + cy * cy + cz * cz > best) best = cx * cx + cy * cy + cz * cz, i2 = k;
    }
    best = 0.0;
    for (u32 k = 0; k < n; ++k)
        if (std::abs(six(i0, i1, i2, k)) > best) best = std::abs(six(i0, i1, i2, k)), i3 = k;
    const double least = reach * reach * reach * 1e-9;
    if (best <= least) return 0.0;
    if (six(i0, i1, i2, i3) < 0.0) std::swap(i1, i2);
    std::vector<std::array<u32, 3>> faces{{i0, i1, i2}, {i0, i3, i1}, {i1, i3, i2}, {i2, i3, i0}};
    std::vector<std::array<u32, 3>> kept;
    std::vector<std::array<u32, 2>> rim;
    for (u32 k = 0; k < n; ++k) {
        if (k == i0 || k == i1 || k == i2 || k == i3) continue;
        kept.clear();
        rim.clear();
        for (const auto& f : faces) {
            if (six(f[0], f[1], f[2], k) >= -least) {
                kept.push_back(f);
                continue;
            }
            for (usize e = 0; e < 3; ++e) {
                const std::array<u32, 2> edge{f[e], f[(e + 1) % 3]};
                const auto back = std::find(rim.begin(), rim.end(), std::array<u32, 2>{edge[1], edge[0]});
                if (back != rim.end())
                    rim.erase(back);
                else
                    rim.push_back(edge);
            }
        }
        for (const auto& e : rim) kept.push_back({e[0], e[1], k});
        faces.swap(kept);
    }
    double sum = 0.0;
    for (const auto& f : faces) sum += six(f[0], f[1], f[2], i0);
    return std::abs(sum) / 6.0;
}

// The mesh's farthest corners along 50 directions (its hull, near enough to compare by).
std::vector<Vec3> extremes(const TriangleMesh& mesh) {
    constexpr usize ways = 25;
    std::array<Vec3, ways * 2> far{};
    std::array<float, ways * 2> along;
    along.fill(-std::numeric_limits<float>::max());
    for (const u32 i : mesh.indices) {
        const Vec3& p = mesh.vertices[i].position;
        const float x = p.x * 0.5f, y = p.y * 0.5f, z = p.z * 0.5f;
        const float d[ways] = {p.x, p.y, p.z, p.x + p.y, p.x - p.y, p.x + p.z, p.x - p.z, p.y + p.z, p.y - p.z,
                               p.x + p.y + p.z, p.x + p.y - p.z, p.x - p.y + p.z, p.x - p.y - p.z,
                               p.x + y, p.x - y, p.x + z, p.x - z, p.y + x, p.y - x, p.y + z, p.y - z, p.z + x, p.z - x, p.z + y, p.z - y};
        for (usize k = 0; k < ways; ++k) {
            if (d[k] > along[k * 2]) along[k * 2] = d[k], far[k * 2] = p;
            if (-d[k] > along[k * 2 + 1]) along[k * 2 + 1] = -d[k], far[k * 2 + 1] = p;
        }
    }
    std::vector<Vec3> out;
    if (mesh.indices.empty()) return out;
    for (const Vec3& p : far)
        if (std::none_of(out.begin(), out.end(), [&](const Vec3& q) { return q.x == p.x && q.y == p.y && q.z == p.z; })) out.push_back(p);
    return out;
}

constexpr usize k_split_planes = 6;     // of a solid's own faces, the planes tried
constexpr double k_fits = 0.05;         // of a hull, the share that may be empty
constexpr double k_empty_of_all = 0.01; // of the whole piece, the empty space not worth another part

} // namespace

std::vector<std::vector<Vec3>> convex_parts(const TriangleMesh& piece, usize most, const std::atomic<bool>* stop) {
    std::vector<std::vector<Vec3>> out;
    const auto hull_of = [](const TriangleMesh& m) {
        std::vector<Vec3> corners;
        std::vector<u8> seen(m.vertices.size(), 0);
        for (const u32 i : m.indices)
            if (!seen[i]) seen[i] = 1, corners.push_back(m.vertices[i].position);
        return hull_points(corners);
    };
    const auto stopped = [stop] { return stop != nullptr && stop->load(std::memory_order_relaxed); };
    if (piece.indices.empty() || most == 0 || stopped()) return out;
    struct Solid {
        Work work;
        double hull = 0.0;  // its hull's volume
        double volume = 0.0;
        double empty = 0.0; // of it, what the solid does not fill
        bool done = false;  // no plane parts it better
    };
    const auto solid = [](Work&& w) {
        Solid s;
        s.hull = hull_volume(extremes(w.mesh));
        s.volume = std::max(volume_of(w.mesh), 0.0);
        s.empty = s.hull - s.volume;
        s.work = std::move(w);
        return s;
    };
    std::vector<Solid> solids;
    solids.push_back(solid(start_work(piece, {})));
    const double enough = solids[0].hull * k_empty_of_all;
    const auto nothing = [&](const Solid& s) { return s.volume <= s.hull * 1e-3; };
    if (nothing(solids[0])) most = 1; // (open, or a sheet: its hull)
    Bench bench;
    while (solids.size() < most) {
        if (stopped()) return out;
        // The one with the most empty space, where that is worth parting.
        usize pick = solids.size();
        for (usize i = 0; i < solids.size(); ++i) {
            const Solid& s = solids[i];
            if (s.done || s.empty <= enough || s.empty <= s.hull * k_fits) continue;
            if (pick == solids.size() || s.empty > solids[pick].empty) pick = i;
        }
        if (pick == solids.size()) break;
        const TriangleMesh& mesh = solids[pick].work.mesh;
        const Bounds box = bounds_of(mesh);
        const float slack = length(box.size()) * 1e-3f;
        // Planes of its own faces that have some of it on both sides (a room's inner walls, a
        // doorway's jambs), the largest first, and the middle of each way.
        struct Face {
            Plane plane;
            float area = 0.0f;
        };
        std::vector<Face> faces;
        for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const Vec3& a = mesh.vertices[mesh.indices[t]].position;
            const Vec3 n2 = cross(mesh.vertices[mesh.indices[t + 1]].position - a, mesh.vertices[mesh.indices[t + 2]].position - a);
            const float twice = length(n2);
            if (twice <= slack * slack) continue;
            const Vec3 n = n2 / twice;
            Face* same_plane = nullptr;
            for (Face& f : faces)
                if (dot(f.plane.normal, n) > 0.999f && std::abs(dot(a - f.plane.point, f.plane.normal)) < slack) {
                    same_plane = &f;
                    break;
                }
            if (same_plane != nullptr)
                same_plane->area += twice * 0.5f;
            else if (faces.size() < 256)
                faces.push_back({{a, n}, twice * 0.5f});
        }
        const std::vector<Vec3> ends = extremes(mesh);
        std::erase_if(faces, [&](const Face& f) {
            bool over = false, under = false;
            for (const Vec3& p : ends) {
                const float d = dot(p - f.plane.point, f.plane.normal);
                over = over || d > slack;
                under = under || d < -slack;
            }
            return !over || !under;
        });
        std::stable_sort(faces.begin(), faces.end(), [](const Face& a, const Face& b) { return a.area > b.area; });
        if (faces.size() > k_split_planes) faces.resize(k_split_planes);
        // (A hair out from the face, into the hollow it looks on: cut in the face itself, the hollow's
        // side would keep it, a sheet of nothing as wide as before.)
        for (Face& f : faces) f.plane.point = f.plane.point + f.plane.normal * (slack * 0.5f);
        const Vec3 middle = (box.low + box.high) * 0.5f;
        faces.push_back({{middle, {1.0f, 0.0f, 0.0f}}, 0.0f});
        faces.push_back({{middle, {0.0f, 1.0f, 0.0f}}, 0.0f});
        faces.push_back({{middle, {0.0f, 0.0f, 1.0f}}, 0.0f});
        // The least hull in all, and of what is still hollow the least hull: a wall sliced off a room
        // empties nothing yet, but leaves less to part.
        const auto cost = [&](const Plane& plane, bool over) {
            const TriangleMesh side = clip_by_plane(mesh, plane.point, over ? plane.normal : -plane.normal);
            const double hull = hull_volume(extremes(side));
            const double empty = hull - volume_about(side, plane.point);
            return empty > hull * k_fits && empty > enough ? hull * 1.5 : hull;
        };
        double least = solids[pick].hull * 1.5 * 0.99;
        const Plane* best = nullptr;
        for (const Face& f : faces) {
            // (A halving only where no face's plane helps: it seldom leaves less to part.)
            if (f.area <= 0.0f && best != nullptr) break;
            if (stopped()) return out;
            const double two = cost(f.plane, true) + cost(f.plane, false);
            if (two < least) least = two, best = &f.plane;
        }
        if (best == nullptr) {
            // (No one cut helps yet: halved the long way, two may.)
            const Vec3 size = box.size();
            best = &faces[faces.size() - (size.x >= size.y && size.x >= size.z ? 3u : size.y >= size.z ? 2u : 1u)].plane;
        }
        Work low = solids[pick].work, high = std::move(solids[pick].work);
        const Plane plane = *best;
        cut_by(low, 0, plane, bench);
        cut_by(high, 0, {plane.point, -plane.normal}, bench);
        if (low.mesh.indices.empty() || high.mesh.indices.empty()) {
            solids[pick] = solid(std::move(low.mesh.indices.empty() ? high : low));
            solids[pick].done = true;
            continue;
        }
        solids[pick] = solid(std::move(low));
        solids.push_back(solid(std::move(high)));
        std::erase_if(solids, nothing);
    }
    for (const Solid& s : solids) {
        std::vector<Vec3> hull = hull_of(s.work.mesh);
        if (hull.size() >= 4) out.push_back(std::move(hull));
    }
    if (out.empty()) out.push_back(hull_of(piece));
    return out;
}

} // namespace giant::geometry
