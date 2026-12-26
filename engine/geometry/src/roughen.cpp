#include "giant/geometry/roughen.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace giant::geometry {

namespace {

constexpr float k_step_min = 0.10f; // metres from tooth to tooth, by how long the line is
constexpr float k_step_max = 0.35f;
constexpr float k_steps = 10.0f;    // about so many to a line
constexpr u32 k_most_steps = 32;
constexpr float k_tooth = 0.32f;    // how far one goes, in steps
constexpr float k_cell = 0.25f;     // metres: the squares sharp edges are looked up in
constexpr usize k_most_edges = 60000;   // a source of more sharp edges is rough by itself
constexpr usize k_most_cells = 2000000; // and squares they may take

struct Place {
    u32 x, y, z;
    bool operator==(const Place&) const = default;
};
struct PlaceHash {
    usize operator()(const Place& p) const {
        return (static_cast<usize>(p.x) * 73856093u) ^ (static_cast<usize>(p.y) * 19349663u) ^ (static_cast<usize>(p.z) * 83492791u);
    }
};
Place place_of(const Vec3& p) {
    const Vec3 q{p.x + 0.0f, p.y + 0.0f, p.z + 0.0f}; // (no minus zero)
    Place k{};
    std::memcpy(&k.x, &q.x, 4);
    std::memcpy(&k.y, &q.y, 4);
    std::memcpy(&k.z, &q.z, 4);
    return k;
}

// The place ids of a mesh's corners: the same for corners at one place.
u32 places_of(const TriangleMesh& mesh, std::vector<u32>& id) {
    std::unordered_map<Place, u32, PlaceHash> seen;
    seen.reserve(mesh.vertices.size());
    id.resize(mesh.vertices.size());
    for (usize v = 0; v < mesh.vertices.size(); ++v) id[v] = seen.emplace(place_of(mesh.vertices[v].position), static_cast<u32>(seen.size())).first->second;
    return static_cast<u32>(seen.size());
}

u64 edge_key(u32 a, u32 b) { return (static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b); }

i32 cell_at(float v) { return static_cast<i32>(std::clamp(std::floor(v / k_cell), -1.0e6f, 1.0e6f)); }
u64 cell_key(i32 x, i32 y, i32 z) {
    const auto part = [](i32 v) { return static_cast<u64>(static_cast<u32>(v + (1 << 20)) & 0x1fffffu); };
    return part(x) | (part(y) << 21) | (part(z) << 42);
}

float to_segment(const Vec3& p, const Vec3& a, const Vec3& b) {
    const Vec3 ab = b - a;
    const float t = std::clamp(dot(p - a, ab) / std::max(dot(ab, ab), 1e-20f), 0.0f, 1.0f);
    return length(p - (a + ab * t));
}

u32 mix(u32 h) {
    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    return h ^ (h >> 16);
}

// A smooth noise, -1 to 1 each way, at `p` (a cell a unit).
Vec3 noise(const Vec3& p) {
    const Vec3 c{std::floor(p.x), std::floor(p.y), std::floor(p.z)};
    const auto ease = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float tx = ease(p.x - c.x), ty = ease(p.y - c.y), tz = ease(p.z - c.z);
    const auto whole = [](float v) { return static_cast<u32>(static_cast<i32>(std::clamp(v, -1.0e9f, 1.0e9f))); };
    const u32 x = whole(c.x), y = whole(c.y), z = whole(c.z);
    Vec3 sum{};
    for (u32 k = 0; k < 8; ++k) {
        const u32 dx = k & 1u, dy = (k >> 1) & 1u, dz = k >> 2;
        const u32 h = mix(((x + dx) * 73856093u) ^ ((y + dy) * 19349663u) ^ ((z + dz) * 83492791u));
        const u32 h2 = mix(h + 0x9E3779B9u), h3 = mix(h2 + 0x9E3779B9u);
        const float w = (dx ? tx : 1.0f - tx) * (dy ? ty : 1.0f - ty) * (dz ? tz : 1.0f - tz);
        const auto unit = [](u32 v) { return static_cast<float>(v >> 8) * (2.0f / 16777216.0f) - 1.0f; };
        sum += Vec3{unit(h), unit(h2), unit(h3)} * w;
    }
    return sum;
}

// A straight line of a piece where faces meet, from corner to corner, and its teeth.
struct Line {
    Vec3 from, along; // along: a unit
    float length = 0.0f;
    std::vector<Vec3> moved; // at each step, how far (none at its two ends)
    // How far what lies `at` metres along it is moved: straight from tooth to tooth.
    Vec3 at(float s) const {
        const float k = std::clamp(s / length, 0.0f, 1.0f) * static_cast<float>(moved.size() - 1);
        const usize i = std::min(static_cast<usize>(k), moved.size() - 2);
        const float t = k - static_cast<float>(i);
        return moved[i] * (1.0f - t) + moved[i + 1] * t;
    }
};

// A tooth can reach past the far side of a thin triangle and turn it over: two triangles of one flat
// face, one of them turned over, are parted along their other diagonal where that lays both right.
void unfold(TriangleMesh& mesh, const std::vector<u16>& materials, std::vector<Vec3>& facing) {
    const usize triangles = mesh.indices.size() / 3;
    const auto at = [&](u32 v) -> const Vec3& { return mesh.vertices[v].position; };
    const auto area = [&](u32 a, u32 b, u32 c, const Vec3& n) { return dot(cross(at(b) - at(a), at(c) - at(a)), n); };
    std::vector<u32> id;
    places_of(mesh, id);
    // (Corners at one place may be several, each triangle its own: as one where the texture runs on.)
    const auto as_one = [&](u32 a, u32 b) {
        const Vertex &p = mesh.vertices[a], &q = mesh.vertices[b];
        return a == b || (std::abs(p.uv.u - q.uv.u) + std::abs(p.uv.v - q.uv.v) < 1e-3f && dot(p.normal, q.normal) > 0.999f);
    };
    // Is the texture laid the same way over both, abc and bad?
    const auto runs_on = [&](u32 a, u32 b, u32 c, u32 d, float one, float two, const Vec3& n) {
        if (one < two) std::swap(a, b), std::swap(c, d), std::swap(one, two);
        if (one <= 1e-9f) return false;
        const float wa = area(b, c, d, n) / one, wb = area(c, a, d, n) / one, wc = 1.0f - wa - wb;
        const TexCoord &p = mesh.vertices[a].uv, &q = mesh.vertices[b].uv, &r = mesh.vertices[c].uv, &s = mesh.vertices[d].uv;
        return std::abs(p.u * wa + q.u * wb + r.u * wc - s.u) + std::abs(p.v * wa + q.v * wb + r.v * wc - s.v) < 2e-3f * (1.0f + std::abs(wa) + std::abs(wb));
    };
    std::unordered_map<u64, u32> side; // the triangle on the left of each edge, by its corners' places in order
    const auto key = [](u32 a, u32 b) { return (static_cast<u64>(a) << 32) | b; };
    side.reserve(mesh.indices.size());
    for (u32 t = 0; t < triangles; ++t)
        for (u32 k = 0; k < 3; ++k) side[key(id[mesh.indices[t * 3 + k]], id[mesh.indices[t * 3 + (k + 1) % 3]])] = t;
    constexpr float k_none = 1e-9f;
    // (Each parting lays right what it touches; a few rounds, for those that wait on another.)
    for (u32 round = 0; round < 24; ++round) {
        bool changed = false;
        for (u32 t = 0; t < triangles; ++t) {
            for (u32 k = 0; k < 3; ++k) {
                const u32 a = mesh.indices[t * 3 + k], b = mesh.indices[t * 3 + (k + 1) % 3], c = mesh.indices[t * 3 + (k + 2) % 3];
                const auto beside = side.find(key(id[b], id[a]));
                if (beside == side.end() || beside->second == t) continue;
                const u32 o = beside->second;
                if (materials[o] != materials[t]) continue;
                const Vec3 n = length(facing[t]) > 0.5f ? facing[t] : facing[o];
                if (length(n) < 0.5f || (length(facing[o]) > 0.5f && dot(facing[o], n) < 0.9995f)) continue;
                u32 d = ~0u, a2 = a, b2 = b; // the other's own corners there
                for (u32 q = 0; q < 3; ++q) {
                    const u32 v = mesh.indices[o * 3 + q];
                    (id[v] == id[a] ? a2 : id[v] == id[b] ? b2 : d) = v;
                }
                if (d == ~0u || id[d] == id[c] || !as_one(a, a2) || !as_one(b, b2) || side.contains(key(id[c], id[d])) || side.contains(key(id[d], id[c]))) continue;
                const float one_now = area(a, b, c, n), two_now = area(b, a, d, n);
                const float one_then = area(a, d, c, n), two_then = area(d, b, c, n);
                const auto over = [](float v) { return std::max(-v, 0.0f); };
                const float now = over(one_now) + over(two_now), then = over(one_then) + over(two_then);
                if (then > now - k_none) {
                    // Neither turned over: the plumper way (Delaunay's), so that the next has room.
                    if (now > k_none || then > k_none || std::min(one_then, two_then) <= k_none || !runs_on(a, b, c, d, one_now, two_now, n)) continue;
                    const Vec3 ca = at(a) - at(c), cb = at(b) - at(c), da = at(a) - at(d), db = at(b) - at(d);
                    const float cos_c = dot(ca, cb), cos_d = dot(da, db), sin_c = std::max(one_now, 0.0f), sin_d = std::max(two_now, 0.0f);
                    const float size = length(ca) * length(cb) * length(da) * length(db);
                    if (sin_c * cos_d + cos_c * sin_d >= -1e-3f * size) continue; // (the angles across add up to under half a turn)
                }
                side.erase(key(id[a], id[b]));
                side.erase(key(id[b], id[a]));
                const std::array<u32, 3> one{a, d, c}, two{d, b, c};
                for (u32 q = 0; q < 3; ++q) {
                    mesh.indices[t * 3 + q] = one[q];
                    mesh.indices[o * 3 + q] = two[q];
                }
                for (u32 q = 0; q < 3; ++q) {
                    side[key(id[one[q]], id[one[(q + 1) % 3]])] = t;
                    side[key(id[two[q]], id[two[(q + 1) % 3]])] = o;
                }
                facing[t] = facing[o] = n;
                changed = true;
                break;
            }
        }
        if (!changed) return;
    }
}

} // namespace

bool breaks_ragged(BreakStyle style) {
    return style == BreakStyle::chunks || style == BreakStyle::courses || style == BreakStyle::crumbs;
}

Roughen::Roughen(const TriangleMesh& source, BreakStyle style) {
    if (!breaks_ragged(style)) return;
    std::vector<u32> id;
    places_of(source, id);
    struct Beside {
        Vec3 normal;
        u32 a = 0, b = 0;
        u32 count = 0;
        bool sharp = false;
    };
    std::unordered_map<u64, Beside> edges;
    edges.reserve(source.indices.size() / 2);
    for (usize t = 0; t + 2 < source.indices.size(); t += 3) {
        const Vec3& a = source.vertices[source.indices[t]].position;
        const Vec3 n = normalize_or_zero(cross(source.vertices[source.indices[t + 1]].position - a, source.vertices[source.indices[t + 2]].position - a));
        for (usize k = 0; k < 3; ++k) {
            const u32 i = source.indices[t + k], j = source.indices[t + (k + 1) % 3];
            if (id[i] == id[j]) continue;
            Beside& e = edges[edge_key(id[i], id[j])];
            if (e.count++ == 0)
                e.normal = n, e.a = i, e.b = j;
            else if (dot(e.normal, n) < 0.9995f)
                e.sharp = true;
        }
    }
    usize sharp = 0;
    for (const auto& [key, e] : edges) sharp += e.sharp || e.count != 2;
    if (sharp > k_most_edges) return;
    usize taken = 0;
    for (const auto& [key, e] : edges) {
        if (!e.sharp && e.count == 2) continue;
        const Vec3 &a = source.vertices[e.a].position, &b = source.vertices[e.b].position;
        const u32 number = static_cast<u32>(m_edges.size());
        m_edges.push_back({a, b});
        // The squares it goes through (looked up with those round them).
        const u32 steps = static_cast<u32>(std::min(length(b - a) / (0.5f * k_cell), 1.0e6f)) + 1;
        u64 last = ~u64{0};
        for (u32 s = 0; s <= steps; ++s) {
            const Vec3 p = a + (b - a) * (static_cast<float>(s) / static_cast<float>(steps));
            const u64 cell = cell_key(cell_at(p.x), cell_at(p.y), cell_at(p.z));
            if (cell == last) continue;
            last = cell;
            m_near[cell].push_back(number);
            if (++taken > k_most_cells) return; // (far too large a thing for its detail: left as it is cut)
        }
    }
    m_on = true;
}

float Roughen::room(const Vec3& at, float most) const {
    if (!m_on) return 0.0f;
    float near = std::min(most * 2.0f, k_cell);
    const i32 x = cell_at(at.x), y = cell_at(at.y), z = cell_at(at.z);
    for (i32 dz = -1; dz <= 1; ++dz)
        for (i32 dy = -1; dy <= 1; ++dy)
            for (i32 dx = -1; dx <= 1; ++dx) {
                const auto found = m_near.find(cell_key(x + dx, y + dy, z + dz));
                if (found == m_near.end()) continue;
                for (const u32 e : found->second) near = std::min(near, to_segment(at, m_edges[e][0], m_edges[e][1]));
            }
    return 0.5f * near;
}

void Roughen::apply(TriangleMesh& piece, std::vector<u16>& materials, u16 inside, const Vec3& offset) const {
    const usize triangles = piece.indices.size() / 3;
    if (!m_on || triangles == 0 || materials.size() != triangles) return;
    std::vector<u32> id;
    const u32 places = places_of(piece, id);
    std::vector<Vec3> where(places);
    for (usize v = 0; v < id.size(); ++v) where[id[v]] = piece.vertices[v].position;
    std::vector<Vec3> normals(triangles);
    for (usize t = 0; t < triangles; ++t) {
        const Vec3& a = piece.vertices[piece.indices[t * 3]].position;
        normals[t] = normalize_or_zero(cross(piece.vertices[piece.indices[t * 3 + 1]].position - a, piece.vertices[piece.indices[t * 3 + 2]].position - a));
    }

    // The edges to be broken: between a cut face and the outside. (Not those between two cut faces:
    // one near the outside would come through it.)
    struct Edge {
        u32 a = 0, b = 0; // places
        std::array<u32, 2> triangle{};
        u32 count = 0;
        u32 line = ~0u;
        bool broken = false;
        Vec3 normal{}; // the outside's
    };
    std::unordered_map<u64, u32> number;
    std::vector<Edge> edges;
    for (usize t = 0; t < triangles; ++t) {
        // (One of two corners at one place is the same edge there and back: it would hide that the
        // edge lies between two faces.)
        const u32 p0 = id[piece.indices[t * 3]], p1 = id[piece.indices[t * 3 + 1]], p2 = id[piece.indices[t * 3 + 2]];
        if (p0 == p1 || p1 == p2 || p2 == p0) continue;
        for (usize k = 0; k < 3; ++k) {
            const u32 a = id[piece.indices[t * 3 + k]], b = id[piece.indices[t * 3 + (k + 1) % 3]];
            const auto [it, added] = number.emplace(edge_key(a, b), static_cast<u32>(edges.size()));
            if (added) edges.push_back({std::min(a, b), std::max(a, b)});
            Edge& e = edges[it->second];
            if (e.count < 2) e.triangle[e.count] = static_cast<u32>(t);
            ++e.count;
        }
    }
    std::vector<std::array<u32, 2>> of(places, {~0u, ~0u}); // the broken edges at each place
    std::vector<u32> degree(places, 0);
    for (u32 i = 0; i < edges.size(); ++i) {
        Edge& e = edges[i];
        if (e.count != 2) continue;
        const u32 s = e.triangle[0], t = e.triangle[1];
        const bool cut_s = materials[s] == inside, cut_t = materials[t] == inside;
        if (cut_s == cut_t) continue;
        e.broken = true;
        e.normal = normals[cut_s ? t : s];
        for (const u32 p : {e.a, e.b}) {
            if (degree[p] < 2) of[p][degree[p]] = i;
            ++degree[p];
        }
    }

    // Straight runs of them as one line from corner to corner (what else cut across a face puts
    // corners on the run that the piece beside it does not have).
    const auto other = [&](u32 e, u32 p) { return edges[e].a == p ? edges[e].b : edges[e].a; };
    // The edge going straight on from `e`, the last of a run that began at `start`, past its end `p`.
    const auto onward = [&](u32 e, u32 p, u32 start) -> u32 {
        if (degree[p] != 2) return ~0u;
        const u32 next = of[p][0] == e ? of[p][1] : of[p][0];
        if (next == e) return ~0u;
        // (A triangle of no area has no normal: it lies as what it runs on from.)
        const Vec3 &n = edges[e].normal, &m = edges[next].normal;
        if (length(n) > 0.5f && length(m) > 0.5f && dot(n, m) < 0.9995f) return ~0u;
        // Straight: this corner lies on the line from the run's start to the next, to what a place is
        // good to there (a short edge's own direction says little).
        const float good_to = 2e-5f + 6e-7f * length(where[p] + offset);
        const Vec3 to = where[other(next, p)] - where[start], off = where[p] - where[start];
        const Vec3 whole = normalize_or_zero(to);
        const float along = dot(off, whole);
        return along >= 0.0f && along <= length(to) && length(off - whole * along) < good_to ? next : ~0u;
    };
    std::vector<Line> lines;
    std::vector<Vec3> move(places, Vec3{});
    for (u32 i = 0; i < edges.size(); ++i) {
        if (!edges[i].broken || edges[i].line != ~0u) continue;
        std::vector<u32> run{i};
        std::vector<u32> between; // the places inside the run
        std::array<u32, 2> ends{edges[i].a, edges[i].b};
        for (u32 side = 0; side < 2; ++side) {
            u32 at = i;
            for (u32 next = onward(at, ends[side], ends[1 - side]); next != ~0u && next != i && run.size() <= edges.size(); next = onward(at, ends[side], ends[1 - side])) {
                between.push_back(ends[side]);
                ends[side] = other(next, ends[side]);
                run.push_back(next);
                at = next;
            }
        }
        const u32 line = static_cast<u32>(lines.size());
        Vec3 normal{};
        float longest = 0.0f;
        for (const u32 e : run) {
            edges[e].line = line;
            const float along = length(where[edges[e].b] - where[edges[e].a]);
            if (along > longest && length(edges[e].normal) > 0.5f) longest = along, normal = edges[e].normal;
        }
        Line l;
        l.from = where[ends[0]];
        l.length = length(where[ends[1]] - l.from);
        l.along = normalize_or_zero(where[ends[1]] - l.from);
        const float step = std::clamp(l.length / k_steps, k_step_min, k_step_max);
        const u32 steps = std::min(static_cast<u32>(std::lround(std::min(l.length / step, 1.0e4f))), k_most_steps);
        if (steps >= 2 && longest > 0.0f) {
            l.moved.assign(steps + 1, Vec3{});
            for (u32 s = 1; s < steps; ++s) {
                const Vec3 at = l.from + l.along * (l.length * static_cast<float>(s) / static_cast<float>(steps)) + offset;
                Vec3 m = noise(at / (0.8f * step));
                m = m - normal * dot(m, normal); // (within the outside)
                m = m * (1.6f * k_tooth * step); // (the noise keeps near its middle)
                const float far = length(m), most = room(at, k_tooth * step);
                l.moved[s] = far > most ? m * (most / far) : m;
            }
            for (const u32 p : between) move[p] = l.at(dot(where[p] - l.from, l.along));
        }
        lines.push_back(std::move(l));
    }

    // Each triangle again: its corners moved, and those of its sides that are broken in steps.
    TriangleMesh out;
    std::vector<u16> out_materials;
    std::vector<Vec3> facing; // each one's normal before
    out.vertices.reserve(piece.vertices.size() * 3);
    out.indices.reserve(piece.indices.size() * 3);
    std::vector<u32> kept(piece.vertices.size(), ~0u);
    struct Corner {
        Vec3 weight; // of the triangle's three corners
        Vec3 position;
        u32 vertex = ~0u; // one of the piece's own
    };
    std::vector<Corner> ring;
    for (usize t = 0; t < triangles; ++t) {
        const std::array<u32, 3> v{piece.indices[t * 3], piece.indices[t * 3 + 1], piece.indices[t * 3 + 2]};
        const std::array<const Vertex*, 3> c{&piece.vertices[v[0]], &piece.vertices[v[1]], &piece.vertices[v[2]]};
        // What a corner moved by `m` in the triangle's plane adds to each corner's share (its
        // texture goes on under it).
        const Vec3 e1 = c[1]->position - c[0]->position, e2 = c[2]->position - c[0]->position;
        const float d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), det = d11 * d22 - d12 * d12;
        const auto shift = [&](const Vec3& m) -> Vec3 {
            if (det <= 1e-6f * d11 * d22) return {};
            const float m1 = dot(m, e1), m2 = dot(m, e2);
            const float b = (d22 * m1 - d12 * m2) / det, g = (d11 * m2 - d12 * m1) / det;
            return std::abs(b) + std::abs(g) > 4.0f ? Vec3{} : Vec3{-b - g, b, g};
        };
        const auto make = [&](const Corner& k) -> u32 {
            if (k.vertex != ~0u && kept[k.vertex] != ~0u) return kept[k.vertex];
            Vertex x = k.vertex != ~0u ? piece.vertices[k.vertex] : *c[0];
            x.position = k.position;
            x.uv = {c[0]->uv.u * k.weight.x + c[1]->uv.u * k.weight.y + c[2]->uv.u * k.weight.z,
                    c[0]->uv.v * k.weight.x + c[1]->uv.v * k.weight.y + c[2]->uv.v * k.weight.z};
            if (k.vertex == ~0u) {
                const Vec3 n = normalize_or_zero(c[0]->normal * k.weight.x + c[1]->normal * k.weight.y + c[2]->normal * k.weight.z);
                const Vec3 g = normalize_or_zero(c[0]->tangent * k.weight.x + c[1]->tangent * k.weight.y + c[2]->tangent * k.weight.z);
                if (length(n) > 0.5f) x.normal = n;
                if (length(g) > 0.5f) x.tangent = g;
            }
            out.vertices.push_back(x);
            const u32 made = static_cast<u32>(out.vertices.size() - 1);
            if (k.vertex != ~0u) kept[k.vertex] = made;
            return made;
        };
        ring.clear();
        std::array<usize, 3> starts{};
        u32 split = 0, split_side = 0;
        for (u32 k = 0; k < 3; ++k) {
            const u32 n = (k + 1) % 3;
            const Vec3& from = c[k]->position;
            const Vec3& to = c[n]->position;
            Vec3 weight{k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f};
            const Vec3 m = move[id[v[k]]];
            starts[k] = ring.size();
            ring.push_back({weight + shift(m), from + m, v[k]});
            const auto found = id[v[k]] == id[v[n]] ? number.end() : number.find(edge_key(id[v[k]], id[v[n]]));
            if (found == number.end() || edges[found->second].line == ~0u) continue;
            const Line& l = lines[edges[found->second].line];
            if (l.moved.empty()) continue;
            const float s0 = dot(from - l.from, l.along), s1 = dot(to - l.from, l.along);
            const u32 steps = static_cast<u32>(l.moved.size() - 1);
            const float each = l.length / static_cast<float>(steps);
            const usize before = ring.size();
            for (u32 q = 1; q < steps; ++q) {
                const u32 step = s0 < s1 ? q : steps - q;
                const float s = each * static_cast<float>(step);
                // (Not where one of its own corners is: it is there already.)
                if (s <= std::min(s0, s1) + 0.02f * each || s >= std::max(s0, s1) - 0.02f * each) continue;
                const float f = (s - s0) / (s1 - s0);
                Vec3 w = weight * (1.0f - f);
                (n == 0 ? w.x : n == 1 ? w.y : w.z) += f;
                // (From the line, not from the triangle: the one across the edge has the same bits.)
                ring.push_back({w + shift(l.moved[step]), l.from + l.along * s + l.moved[step]});
            }
            if (ring.size() > before) ++split, split_side = k;
        }
        const auto add = [&](u32 a, u32 b, u32 d) {
            out.indices.insert(out.indices.end(), {a, b, d});
            out_materials.push_back(materials[t]);
            facing.push_back(normals[t]);
        };
        if (split == 0) {
            add(make(ring[0]), make(ring[1]), make(ring[2]));
        } else if (split == 1) {
            // A fan from the corner across.
            const usize count = ring.size();
            const usize tip = starts[(split_side + 2) % 3];
            const u32 top = make(ring[tip]);
            u32 last = make(ring[(tip + 1) % count]);
            for (usize k = 2; k < count; ++k) {
                const u32 next = make(ring[(tip + k) % count]);
                add(top, last, next);
                last = next;
            }
        } else {
            // A fan from its middle.
            const u32 middle = make({{1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f}, (c[0]->position + c[1]->position + c[2]->position) / 3.0f});
            const u32 first = make(ring[0]);
            u32 last = first;
            for (usize k = 1; k <= ring.size(); ++k) {
                const u32 next = k == ring.size() ? first : make(ring[k]);
                add(middle, last, next);
                last = next;
            }
        }
    }
    unfold(out, out_materials, facing);
    piece = std::move(out);
    materials = std::move(out_materials);
}

} // namespace giant::geometry
