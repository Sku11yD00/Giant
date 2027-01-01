#include "giant/geometry/chop.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace giant::geometry {

namespace {

constexpr u32 k_none = 0xFFFFFFFFu;
// Of what crosses a trunk's height, the most that may be another limb's (a twig's) for the trunk to stand alone there.
constexpr float k_strays = 0.1f;

Vertex between(const Vertex& a, const Vertex& b, float t) {
    Vertex v;
    v.position = lerp(a.position, b.position, t);
    const Vec3 n = normalize_or_zero(lerp(a.normal, b.normal, t));
    v.normal = length_squared(n) > 0.5f ? n : a.normal;
    v.uv = {a.uv.u + (b.uv.u - a.uv.u) * t, a.uv.v + (b.uv.v - a.uv.v) * t};
    const Vec3 tg = normalize_or_zero(lerp(a.tangent, b.tangent, t));
    v.tangent = length_squared(tg) > 0.5f ? tg : a.tangent;
    v.bitangent_sign = a.bitangent_sign;
    return v;
}

// The mesh where `inside` (of a place) is not negative: triangles crossing its zero end there,
// their new corners shared along it and handed to `land` to be put exactly on it.
// `edges`, when given, gets each kept triangle's new edge along the zero (two of the mesh
// returned's vertices): where its outline leaves the kept side, then where it comes back.
// `from`, when given, gets each triangle returned's triangle of `mesh` (its index / 3), and
// `edge_from` each edge's.
template <typename Inside, typename Land>
TriangleMesh clip_by(const TriangleMesh& mesh, const Inside& inside, const Land& land,
                     std::vector<std::array<u32, 2>>* edges = nullptr, std::vector<u32>* from = nullptr,
                     std::vector<u32>* edge_from = nullptr) {
    TriangleMesh out;
    std::vector<u32> kept(mesh.vertices.size(), k_none);
    std::unordered_map<u64, u32> cuts; // by the edge cut (its two vertices, low first)
    const auto side = [&](u32 v) { return inside(mesh.vertices[v].position); };
    const auto keep = [&](u32 v) {
        if (kept[v] == k_none) {
            kept[v] = static_cast<u32>(out.vertices.size());
            out.vertices.push_back(mesh.vertices[v]);
        }
        return kept[v];
    };
    const auto cut = [&](u32 a, u32 b) { // a inside, b outside
        const u64 key = (static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b);
        const auto found = cuts.find(key);
        if (found != cuts.end()) return found->second;
        const float da = side(a), db = side(b);
        Vertex v = between(mesh.vertices[a], mesh.vertices[b], da / (da - db));
        land(v.position);
        const u32 index = static_cast<u32>(out.vertices.size());
        out.vertices.push_back(v);
        cuts.emplace(key, index);
        return index;
    };
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const u32 tri[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
        if (tri[0] >= mesh.vertices.size() || tri[1] >= mesh.vertices.size() || tri[2] >= mesh.vertices.size()) continue;
        const bool in[3] = {side(tri[0]) >= 0.0f, side(tri[1]) >= 0.0f, side(tri[2]) >= 0.0f};
        const int count = static_cast<int>(in[0]) + static_cast<int>(in[1]) + static_cast<int>(in[2]);
        if (count == 0) continue;
        if (count == 3) {
            for (const u32 v : tri) out.indices.push_back(keep(v));
            if (from != nullptr) from->push_back(static_cast<u32>(t / 3));
            continue;
        }
        u32 polygon[4];
        u32 n = 0;
        u32 made[2]; // where the outline leaves the kept side, and where it comes back
        u32 made_count = 0;
        for (u32 k = 0; k < 3; ++k) {
            const u32 a = tri[k], b = tri[(k + 1) % 3];
            if (in[k]) polygon[n++] = keep(a);
            if (in[k] != in[(k + 1) % 3]) {
                polygon[n++] = in[k] ? cut(a, b) : cut(b, a);
                made[in[k] ? 0 : 1] = polygon[n - 1];
                ++made_count;
            }
        }
        if (edges != nullptr && made_count == 2 && made[0] != made[1]) {
            edges->push_back({made[0], made[1]});
            if (edge_from != nullptr) edge_from->push_back(static_cast<u32>(t / 3));
        }
        for (u32 k = 1; k + 1 < n; ++k) {
            if (polygon[0] == polygon[k] || polygon[k] == polygon[k + 1] || polygon[0] == polygon[k + 1]) continue;
            out.indices.push_back(polygon[0]);
            out.indices.push_back(polygon[k]);
            out.indices.push_back(polygon[k + 1]);
            if (from != nullptr) from->push_back(static_cast<u32>(t / 3));
        }
    }
    return out;
}

// The mesh on one side of a height: at or above it (`above`), or at or below.
TriangleMesh clip(const TriangleMesh& mesh, float y, bool above) {
    return clip_by(
        mesh, [&](const Vec3& p) { return above ? p.y - y : y - p.y; }, [&](Vec3& p) { p.y = y; });
}

void append(TriangleMesh& to, const TriangleMesh& more) {
    const u32 first = static_cast<u32>(to.vertices.size());
    to.vertices.insert(to.vertices.end(), more.vertices.begin(), more.vertices.end());
    for (const u32 i : more.indices) to.indices.push_back(first + i);
}

// A triangle of three new vertices, wound to face along `facing`.
void add_triangle(TriangleMesh& mesh, Vertex a, Vertex b, Vertex c, const Vec3& facing) {
    if (dot(cross(b.position - a.position, c.position - a.position), facing) < 0.0f) std::swap(b, c);
    const u32 first = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.push_back(a);
    mesh.vertices.push_back(b);
    mesh.vertices.push_back(c);
    for (u32 k = 0; k < 3; ++k) mesh.indices.push_back(first + k);
}

bool usable(const TrunkSection& s) {
    return s.found && std::isfinite(s.radius) && s.radius > 1e-4f && std::isfinite(s.center.x) &&
           std::isfinite(s.center.y) && std::isfinite(s.center.z);
}

} // namespace

TriangleMesh clip_by_plane(const TriangleMesh& mesh, const Vec3& point, const Vec3& normal,
                           std::vector<std::array<u32, 2>>* edges, std::vector<u32>* from, std::vector<u32>* edge_from) {
    return clip_by(
        mesh, [&](const Vec3& p) { return dot(p - point, normal); },
        [&](Vec3& p) { p = p - normal * (dot(p - point, normal) / std::max(dot(normal, normal), 1e-20f)); }, edges, from,
        edge_from);
}

TriangleMesh slice_mesh(const TriangleMesh& mesh, float low, float high) {
    if (std::isnan(low) || std::isnan(high) || low > high) return {};
    TriangleMesh out = std::isfinite(low) ? clip(mesh, low, true) : mesh;
    if (std::isfinite(high)) out = clip(out, high, false);
    return out;
}

namespace {
// trunk_section, its middle as seen from `under`'s.
TrunkSection section_about(const TriangleMesh& mesh, float y, float reach, const TrunkSection& under, bool* alone) {
    const Vec3 about = under.center;
    float all = 0.0f; // how much crosses the height, in all
    struct Piece {
        Vec3 middle;
        float length;
    };
    std::vector<Piece> pieces;
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        Vec3 ends[2];
        u32 n = 0;
        for (u32 k = 0; k < 3 && n < 2; ++k) {
            const u32 ia = mesh.indices[t + k], ib = mesh.indices[t + (k + 1) % 3];
            if (ia >= mesh.vertices.size() || ib >= mesh.vertices.size()) break;
            const Vec3& a = mesh.vertices[ia].position;
            const Vec3& b = mesh.vertices[ib].position;
            if ((a.y >= y) == (b.y >= y)) continue;
            ends[n++] = lerp(a, b, (y - a.y) / (b.y - a.y));
        }
        if (n < 2) continue;
        const Vec3 middle = (ends[0] + ends[1]) * 0.5f - Vec3{about.x, 0.0f, about.z}; // (from the axis, until the end)
        all += length(ends[1] - ends[0]);
        if (middle.x * middle.x + middle.z * middle.z > reach * reach) continue;
        pieces.push_back({middle, length(ends[1] - ends[0])});
    }
    TrunkSection out;
    const auto measure = [&](float within) {
        Vec3 sum{};
        float weight = 0.0f;
        for (const Piece& p : pieces) {
            if (within > 0.0f && length(p.middle - out.center) > within) continue;
            sum = sum + p.middle * p.length;
            weight += p.length;
        }
        if (!(weight > 0.0f)) return false;
        const Vec3 center = sum * (1.0f / weight);
        float radius = 0.0f;
        for (const Piece& p : pieces) {
            if (within > 0.0f && length(p.middle - out.center) > within) continue;
            radius += length(p.middle - center) * p.length;
        }
        out.center = {center.x, y, center.z};
        out.radius = radius / weight;
        return true;
    };
    if (!measure(0.0f)) return out;
    // Again without what passes by: the trunk is what is nearest the axis.
    float nearest = std::numeric_limits<float>::max();
    for (const Piece& p : pieces) nearest = std::min(nearest, std::sqrt(p.middle.x * p.middle.x + p.middle.z * p.middle.z));
    out.center = {0.0f, y, 0.0f};
    const Vec3 axis = out.center;
    float within = std::max({3.0f * nearest, 1.5f * under.radius, 0.05f});
    const float first = within;
    if (!measure(within)) return out;
    // (The axis close to the bark, as of a trunk that leans or stands beside it: that near, only a
    // patch of bark was found. Farther, until what is found goes round its own middle; bark open
    // on one side never does, and is what it was.)
    const TrunkSection patch = out;
    const auto goes_round = [&] {
        u32 seen = 0;
        for (const Piece& p : pieces) {
            if (length(p.middle - axis) > within) continue;
            const float turn = std::atan2(p.middle.x - out.center.x, p.middle.z - out.center.z) / (2.0f * k_pi) + 0.5f;
            seen |= 1u << std::min(static_cast<u32>(std::max(turn, 0.0f) * 16.0f), 15u);
        }
        u32 gap = 0;
        for (u32 k = 0; k < 32; ++k) { // (twice round: a gap over the start is one)
            gap = (seen >> (k % 16) & 1u) != 0 ? 0 : gap + 1;
            if (gap > 3) return false;
        }
        return true;
    };
    while (!goes_round()) {
        within *= 1.5f;
        out.center = axis;
        if (within > 2.0f * reach || !measure(within)) {
            out = patch;
            break;
        }
    }
    const int passes = within > first ? 6 : 2; // (come at from beside it: its middle takes a few more)
    for (int pass = 0; pass < passes; ++pass) {
        if (!measure(2.0f * out.radius)) return out;
    }
    out.found = out.radius > 0.0f;
    if (!out.found) return out;
    if (alone != nullptr) {
        float own = 0.0f;
        for (const Piece& p : pieces) own += length(p.middle - out.center) <= 1.6f * out.radius ? p.length : 0.0f;
        *alone = own >= (1.0f - k_strays) * all;
    }
    // Its outline: the farthest crossing in each step of angle (the bark, not a fold inside it),
    // steps nothing crosses filled from their neighbours, then evened a little.
    std::array<float, k_outline_steps> far{};
    for (const Piece& p : pieces) {
        const float dx = p.middle.x - out.center.x, dz = p.middle.z - out.center.z;
        const float d = std::sqrt(dx * dx + dz * dz);
        // (Only what is about where the bark is: a branch leaving the trunk here, or one passing
        // close by, is not its outline; those steps are filled from their neighbours.)
        if (d > 1.45f * out.radius || d < 0.6f * out.radius) continue;
        float turn = std::atan2(dx, dz) / (2.0f * k_pi);
        turn -= std::floor(turn);
        const u32 step = std::min<u32>(static_cast<u32>(turn * static_cast<float>(k_outline_steps) + 0.5f) % k_outline_steps,
                                       k_outline_steps - 1);
        far[step] = std::max(far[step], d);
    }
    u32 filled = 0;
    for (const float f : far) filled += f > 0.0f ? 1u : 0u;
    if (filled * 2 < k_outline_steps) return out; // (too little to go by: round)
    for (u32 k = 0; k < k_outline_steps; ++k) {
        if (far[k] > 0.0f) continue;
        float before = 0.0f, after = 0.0f;
        for (u32 s = 1; s < k_outline_steps && before == 0.0f; ++s) before = far[(k + k_outline_steps - s) % k_outline_steps];
        for (u32 s = 1; s < k_outline_steps && after == 0.0f; ++s) after = far[(k + s) % k_outline_steps];
        out.outline[k] = 0.5f * (before + after);
    }
    for (u32 k = 0; k < k_outline_steps; ++k) {
        if (far[k] > 0.0f) out.outline[k] = far[k];
    }
    const std::array<float, k_outline_steps> rough = out.outline;
    for (u32 k = 0; k < k_outline_steps; ++k) {
        out.outline[k] = 0.25f * rough[(k + k_outline_steps - 1) % k_outline_steps] + 0.5f * rough[k] +
                         0.25f * rough[(k + 1) % k_outline_steps];

    }
    return out;
}
} // namespace

TrunkSection trunk_section(const TriangleMesh& mesh, float y, float reach, const TrunkSection& under, bool* alone) {
    if (alone != nullptr) *alone = false;
    TrunkSection out = section_about(mesh, y, reach, under, alone);
    if (out.found) out.center = out.center + Vec3{under.center.x, 0.0f, under.center.z};
    return out;
}

bool round_enough(const TrunkSection& s) {
    if (!(s.outline[0] > 0.0f)) return true;
    for (const float r : s.outline) {
        if (std::fabs(r - s.radius) > 0.06f * s.radius) return false;
    }
    return true;
}

float TrunkSection::reach(float angle) const {
    if (!(outline[0] > 0.0f)) return radius;
    float turn = angle / (2.0f * k_pi);
    turn = (turn - std::floor(turn)) * static_cast<float>(k_outline_steps);
    const u32 k = std::min<u32>(static_cast<u32>(turn), k_outline_steps - 1);
    const float t = turn - static_cast<float>(k);
    return outline[k] + (outline[(k + 1) % k_outline_steps] - outline[k]) * t;
}

TexCoord grain_uv(const TrunkSection& at, const Vec3& p) {
    const float dx = p.x - at.center.x, dz = p.z - at.center.z;
    const float far = std::sqrt(dx * dx + dz * dz);
    if (!(far > 1e-6f)) return {0.5f, 0.5f};
    // (Angles as reach() takes them: from +Z toward +X.)
    const float bark = std::max(at.reach(std::atan2(dx, dz)), 1e-4f);
    const float r = std::min(far / bark, 1.0f) * 0.5f / k_grain_margin;
    return {0.5f + dx / far * r, 0.5f + dz / far * r};
}

TriangleMesh make_cut_face(const TrunkSection& at, bool up, u32 sides) {
    TriangleMesh mesh;
    if (!usable(at)) return mesh;
    sides = std::clamp(sides, 3u, 256u);
    const Vec3 normal{0.0f, up ? 1.0f : -1.0f, 0.0f};
    const auto corner = [&](const Vec3& p) {
        Vertex v;
        v.position = p;
        v.normal = normal;
        v.uv = grain_uv(at, p);
        return v;
    };
    for (u32 s = 0; s < sides; ++s) {
        const float a0 = 2.0f * k_pi * static_cast<float>(s) / static_cast<float>(sides);
        const float a1 = 2.0f * k_pi * static_cast<float>(s + 1) / static_cast<float>(sides);
        add_triangle(mesh, corner(at.center), corner(at.center + Vec3{std::sin(a0), 0.0f, std::cos(a0)} * at.reach(a0)),
                     corner(at.center + Vec3{std::sin(a1), 0.0f, std::cos(a1)} * at.reach(a1)), normal);
    }
    generate_tangents(mesh);
    return mesh;
}

TriangleMesh make_splinters(const TrunkSection& at, bool up, u32 count) {
    TriangleMesh mesh = make_cut_face(at, up);
    if (mesh.indices.empty()) return mesh;
    count = std::clamp(count, 1u, 256u);
    const float way = up ? 1.0f : -1.0f;
    // (The same numbers every time: a tree's stump looks the same on every machine.)
    u32 state = up ? 0x9E3779B9u : 0x7F4A7C15u;
    const auto random = [&] { // 0 to 1
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state >> 8) / 16777216.0f;
    };
    const float r = at.radius;
    const float torn = 2.0f * k_pi * random(); // the side that tore last: its splinters the longest
    for (u32 k = 0; k < count; ++k) {
        // Spread evenly over the section (a sunflower's seeds), inside the bark.
        const float angle = 2.39996323f * static_cast<float>(k) + 0.4f * random();
        const float out = std::sqrt((static_cast<float>(k) + 0.5f) / static_cast<float>(count));
        const Vec3 radial{std::sin(angle), 0.0f, std::cos(angle)};
        const Vec3 tangent{radial.z, 0.0f, -radial.x};
        const float bark = at.reach(angle);
        const float thick = r * (0.05f + 0.05f * random()), wide = r * (0.10f + 0.12f * random());
        const Vec3 foot = at.center + radial * std::max(out * bark - thick, 0.0f);
        const float side = 0.5f + 0.5f * std::cos(angle - torn);
        const float luck = random();
        const float tall = std::min(r * (0.25f + (0.5f + 1.9f * side) * luck * luck), r * k_splinter_reach);
        const Vec3 lean = (radial * (0.10f * (random() - 0.3f)) + tangent * (0.16f * (random() - 0.5f))) * tall;
        const float waist = 0.45f + 0.35f * random(); // how far up it starts to thin, and how much is left there
        // Corners round it at its foot, at its waist and at its tip (a chisel's edge, not a point).
        std::array<Vec3, 4> low, mid, tip;
        // (Its foot stays inside the bark, whatever way the outline goes: it has no underside.)
        const auto inside = [&](const Vec3& p) {
            const float dx = p.x - at.center.x, dz = p.z - at.center.z;
            const float far = std::sqrt(dx * dx + dz * dz), most = 0.98f * at.reach(std::atan2(dx, dz));
            return far > most ? Vec3{at.center.x + dx * most / far, p.y, at.center.z + dz * most / far} : p;
        };
        for (u32 c = 0; c < 4; ++c) {
            const Vec3 to = tangent * (c == 0 || c == 3 ? -wide : wide) + radial * (c < 2 ? -thick : thick);
            low[c] = inside(foot + to);
            mid[c] = inside(foot + to * (0.55f + 0.4f * waist)) + lean * waist + Vec3{0.0f, way * tall * waist, 0.0f};
            tip[c] = inside(foot + to * (c == 0 || c == 3 ? 0.35f : 0.1f)) + lean +
                     Vec3{0.0f, way * tall * (c == 0 || c == 3 ? 1.0f : 0.9f), 0.0f};
        }
        const Vec3 middle = foot + lean * 0.5f + Vec3{0.0f, way * tall * 0.5f, 0.0f};
        // The grain runs along it: each corner keeps to its ring all the way up, nearly.
        const auto corner = [&](const Vec3& p, const Vec3& from, const Vec3& normal) {
            Vertex v;
            v.position = p;
            v.normal = normal;
            v.uv = grain_uv(at, from + radial * (0.04f * std::fabs(p.y - at.center.y)));
            return v;
        };
        const auto face = [&](const Vec3& a, const Vec3& fa, const Vec3& b, const Vec3& fb, const Vec3& c, const Vec3& fc) {
            Vec3 normal = normalize_or_zero(cross(b - a, c - a));
            if (normal == Vec3{}) return;
            if (dot(normal, (a + b + c) * (1.0f / 3.0f) - middle) < 0.0f) normal = normal * -1.0f;
            add_triangle(mesh, corner(a, fa, normal), corner(b, fb, normal), corner(c, fc, normal), normal);
        };
        for (u32 c = 0; c < 4; ++c) {
            const u32 n = (c + 1) % 4;
            face(low[c], low[c], low[n], low[n], mid[n], low[n]);
            face(low[c], low[c], mid[n], low[n], mid[c], low[c]);
            face(mid[c], low[c], mid[n], low[n], tip[n], low[n]);
            face(mid[c], low[c], tip[n], low[n], tip[c], low[c]);
        }
        face(tip[0], low[0], tip[1], low[1], tip[2], low[2]);
        face(tip[0], low[0], tip[2], low[2], tip[3], low[3]);
    }
    generate_tangents(mesh);
    return mesh;
}

std::vector<u8> locks_on_face(const TriangleMesh& mesh, u32 sides) {
    // (Its triangles come first, each from the section's middle to two corners on the rim.)
    std::vector<u8> out(mesh.vertices.size(), 0);
    const usize face = std::min<usize>(usize{3} * std::clamp(sides, 3u, 256u), mesh.indices.size());
    if (face < 3) return out;
    const Vec3 middle = mesh.vertices[mesh.indices[0]].position;
    for (usize k = 0; k < face; ++k) {
        if (mesh.vertices[mesh.indices[k]].position != middle) out[mesh.indices[k]] = 1;
    }
    return out;
}

TriangleMesh make_log(u32 sides) {
    TriangleMesh mesh;
    sides = std::clamp(sides, 6u, 256u);
    for (u32 s = 0; s < sides; ++s) {
        const float u0 = static_cast<float>(s) / static_cast<float>(sides);
        const float u1 = static_cast<float>(s + 1) / static_cast<float>(sides);
        const auto corner = [](float u, float y) {
            Vertex v;
            v.normal = {std::sin(2.0f * k_pi * u), 0.0f, std::cos(2.0f * k_pi * u)};
            v.position = v.normal + Vec3{0.0f, y, 0.0f};
            v.uv = {u, (0.5f - y) * 2.0f}; // (a log is longer than it is round: the bark twice along it)
            return v;
        };
        const Vertex a = corner(u0, -0.5f), b = corner(u1, -0.5f), c = corner(u1, 0.5f), d = corner(u0, 0.5f);
        const Vec3 out = normalize_or_zero(a.normal + b.normal);
        // (Each corner keeps its own round normal; `out` only says which way the triangle faces.)
        add_triangle(mesh, a, b, c, out);
        add_triangle(mesh, a, c, d, out);
    }
    generate_tangents(mesh);
    return mesh;
}

TriangleMesh make_log_ends(u32 sides) {
    TrunkSection top;
    top.center = {0.0f, 0.5f, 0.0f};
    top.radius = 1.0f;
    top.found = true;
    TrunkSection foot = top;
    foot.center.y = -0.5f;
    TriangleMesh mesh = make_cut_face(top, true, sides);
    const TriangleMesh under = make_cut_face(foot, false, sides);
    const u32 base = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.insert(mesh.vertices.end(), under.vertices.begin(), under.vertices.end());
    for (const u32 i : under.indices) mesh.indices.push_back(base + i);
    return mesh;
}

NotchMeshes make_notch(const TrunkSection& low, const TrunkSection& high, u32 stage, u32 stages, u32 sides, float yaw) {
    NotchMeshes out;
    const float tall = high.center.y - low.center.y;
    if (!usable(low) || !usable(high) || !(tall > 1e-4f) || stages < 2) return out;
    sides = std::clamp(sides, 6u, 256u);
    stage = std::clamp(stage, 1u, stages - 1);
    // How deep: a part of the trunk's width, from its +Z side.
    const float deep = k_chop_deepest * static_cast<float>(stage) / static_cast<float>(stages - 1);
    const float back = 1.0f - 2.0f * deep; // cos of the angle where the wedge's back meets the bark
    const float edge = std::acos(std::clamp(back, -1.0f, 1.0f));
    // The sloping face rises a metre a metre (an axe's 45 degrees), less where the band is too low for it.
    const float slope = std::min(1.0f, 0.9f * tall / (2.0f * deep * low.radius));
    const auto rise = [&](float a) { return std::max(std::cos(a) - back, 0.0f) * low.radius * slope; };
    // (Angles here are the wedge's own, 0 its middle: `yaw` on, the trunk's.)
    const auto place = [&](float a, float up) { // `up`: metres over the low section
        const float t = std::clamp(up / tall, 0.0f, 1.0f);
        const Vec3 c = lerp(low.center, high.center, t);
        const float r0 = low.reach(a + yaw);
        const float r = r0 + (high.reach(a + yaw) - r0) * t;
        return Vec3{c.x + std::sin(a + yaw) * r, low.center.y + up, c.z + std::cos(a + yaw) * r};
    };
    // Round the trunk from -pi to pi (0: +Z), with a step at each edge of the wedge.
    std::vector<float> angles;
    for (u32 s = 0; s <= sides; ++s) angles.push_back(-k_pi + 2.0f * k_pi * static_cast<float>(s) / static_cast<float>(sides));
    for (const float e : {-edge, edge}) {
        usize nearest = 0;
        for (usize k = 1; k < angles.size(); ++k) {
            if (std::fabs(angles[k] - e) < std::fabs(angles[nearest] - e)) nearest = k;
        }
        if (std::fabs(angles[nearest] - e) < 0.02f) {
            angles[nearest] = e;
        } else {
            angles.push_back(e);
        }
    }
    std::sort(angles.begin(), angles.end());
    const float around = 2.0f * k_pi * low.radius;
    const auto bark = [&](float a, float up) {
        Vertex v;
        v.position = place(a, up);
        v.normal = {std::sin(a + yaw), 0.0f, std::cos(a + yaw)};
        v.uv = {around * (a + k_pi) / (2.0f * k_pi), -(low.center.y + up)};
        return v;
    };
    const auto wood = [&](float a, float up, const Vec3& normal) {
        Vertex v;
        v.position = place(a, up);
        v.normal = normal;
        v.uv = grain_uv(low, v.position);
        return v;
    };
    const Vec3 up{0.0f, 1.0f, 0.0f};
    const Vec3 under = normalize_or_zero(Vec3{std::sin(yaw) * slope, -1.0f, std::cos(yaw) * slope});
    for (usize k = 0; k + 1 < angles.size(); ++k) {
        const float a0 = angles[k], a1 = angles[k + 1];
        if (!(a1 - a0 > 1e-5f)) continue;
        const float mid = 0.5f * (a0 + a1);
        const Vec3 out_dir{std::sin(mid + yaw), 0.0f, std::cos(mid + yaw)};
        const bool cut = std::cos(mid) > back;
        const float u0 = cut ? rise(a0) : 0.0f, u1 = cut ? rise(a1) : 0.0f;
        // The bark from the wedge's upper lip (or the band's foot) to the band's top.
        add_triangle(out.bark, bark(a0, u0), bark(a1, u1), bark(a1, tall), out_dir);
        add_triangle(out.bark, bark(a0, u0), bark(a1, tall), bark(a0, tall), out_dir);
        if (!cut) continue;
        // The floor and the sloping face, each a fan from the wedge's -edge corner.
        if (a0 > -edge + 1e-4f) {
            add_triangle(out.wood, wood(-edge, 0.0f, up), wood(a0, 0.0f, up), wood(a1, 0.0f, up), up);
            add_triangle(out.wood, wood(-edge, 0.0f, under), wood(a0, u0, under), wood(a1, u1, under), under);
        }
    }
    generate_tangents(out.bark);
    generate_tangents(out.wood);
    return out;
}

NotchMeshes make_notch(const TriangleMesh& band, const TrunkSection& low, const TrunkSection& high, u32 stage, u32 stages,
                       u32 sides, float yaw) {
    const float tall = high.center.y - low.center.y;
    if (band.indices.empty() || !usable(low) || !usable(high) || !(tall > 1e-4f) || stages < 2) {
        return make_notch(low, high, stage, stages, sides, yaw);
    }
    stage = std::clamp(stage, 1u, stages - 1);
    // The wedge here is two planes, so the bark ends exactly where the wood begins whatever the
    // trunk's shape: the floor, level at the cut, from where the wedge's back is (`back` metres from the
    // middle toward `yaw`) outward; and the face sloping up from that line.
    const float deep = k_chop_deepest * static_cast<float>(stage) / static_cast<float>(stages - 1);
    const Vec3 toward{std::sin(yaw), 0.0f, std::cos(yaw)};
    // How deep: a part of the trunk's width along the blows' way, from the bark on that side.
    const float front = low.reach(yaw), rear = low.reach(yaw + k_pi);
    const float back = front - deep * (front + rear); // metres from the middle to the wedge's back
    float widest = low.radius;
    for (const float r : low.outline) widest = std::max(widest, r);
    // (A metre a metre, less where the band is too low for it: the face stays under the band's top.)
    const float slope = std::min(1.0f, 0.9f * tall / std::max(1.05f * front - back, 1e-4f));
    const auto depth = [&](const Vec3& p) { return (p.x - low.center.x) * toward.x + (p.z - low.center.z) * toward.z; };
    const auto over_face = [&](const Vec3& p) { return (p.y - low.center.y) - (depth(p) - back) * slope; };
    NotchMeshes out;
    std::vector<std::array<u32, 2>> lip; // the bark's new edges along the sloping face
    out.bark = clip_by(band, over_face, [](Vec3&) {}, &lip);
    if (out.bark.indices.empty()) return make_notch(low, high, stage, stages, sides, yaw);
    // The wood: fans from the middle of the wedge's back line (on both planes) to the bark's edge.
    const Vec3 hinge = low.center + toward * back;
    const Vec3 up{0.0f, 1.0f, 0.0f};
    const Vec3 under = normalize_or_zero(toward * slope - up);
    const float reach = 1.8f * widest; // (a branch passing through the band beyond the bark is no part of the cut)
    const auto wood = [&](const Vec3& p, const Vec3& normal) {
        Vertex v;
        v.position = p;
        v.normal = normal;
        v.uv = grain_uv(low, p);
        return v;
    };
    const auto near_trunk = [&](const Vec3& p) {
        const float dx = p.x - low.center.x, dz = p.z - low.center.z;
        return dx * dx + dz * dz < reach * reach;
    };
    for (const std::array<u32, 2>& e : lip) {
        const Vec3& a = out.bark.vertices[e[0]].position;
        const Vec3& b = out.bark.vertices[e[1]].position;
        if (!near_trunk(a) || !near_trunk(b)) continue;
        add_triangle(out.wood, wood(hinge, under), wood(a, under), wood(b, under), under);
    }
    // The floor: the band's foot (its edges at the cut's height) from the wedge's back outward.
    const float foot = low.center.y;
    for (usize t = 0; t + 2 < band.indices.size(); t += 3) {
        for (u32 k = 0; k < 3; ++k) {
            Vec3 a = band.vertices[band.indices[t + k]].position;
            Vec3 b = band.vertices[band.indices[t + (k + 1) % 3]].position;
            if (std::fabs(a.y - foot) > 1e-5f || std::fabs(b.y - foot) > 1e-5f) continue;
            if (!near_trunk(a) || !near_trunk(b)) continue;
            const float da = depth(a) - back, db = depth(b) - back;
            if (da <= 0.0f && db <= 0.0f) continue;
            if (da < 0.0f) a = lerp(a, b, da / (da - db));
            if (db < 0.0f) b = lerp(b, a, db / (db - da));
            add_triangle(out.wood, wood(hinge, up), wood(a, up), wood(b, up), up);
        }
    }
    generate_tangents(out.wood);
    return out;
}

std::vector<u8> locks_at(const TriangleMesh& mesh, float low, float high, float within) {
    std::vector<u8> out(mesh.vertices.size(), 0);
    for (usize v = 0; v < mesh.vertices.size(); ++v) {
        const float y = mesh.vertices[v].position.y;
        if (std::fabs(y - low) <= within || std::fabs(y - high) <= within) out[v] = 1;
    }
    return out;
}

std::vector<u8> locks_on_edges(const TriangleMesh& mesh) {
    // Corners at one place count as one (a seam of normals or uvs is no open edge): an edge with
    // one triangle is open.
    struct Place {
        i64 x, y, z;
        bool operator==(const Place&) const = default;
    };
    struct Hash {
        usize operator()(const Place& p) const {
            return static_cast<usize>(p.x * 73856093) ^ static_cast<usize>(p.y * 19349663) ^ static_cast<usize>(p.z * 83492791);
        }
    };
    std::unordered_map<Place, u32, Hash> places;
    std::vector<u32> place(mesh.vertices.size());
    for (usize v = 0; v < mesh.vertices.size(); ++v) {
        const Vec3 p = mesh.vertices[v].position;
        const Place key{std::llround(p.x * 1e4), std::llround(p.y * 1e4), std::llround(p.z * 1e4)};
        place[v] = places.try_emplace(key, static_cast<u32>(places.size())).first->second;
    }
    std::unordered_map<u64, u32> edges;
    const auto edge = [](u32 a, u32 b) { return (static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b); };
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        for (usize k = 0; k < 3; ++k) {
            const u32 a = place[mesh.indices[t + k]], b = place[mesh.indices[t + (k + 1) % 3]];
            if (a != b) ++edges[edge(a, b)];
        }
    }
    std::vector<u8> open(places.size(), 0);
    for (const auto& [key, count] : edges) {
        if (count == 1) open[key >> 32] = open[key & 0xffffffffu] = 1;
    }
    std::vector<u8> out(mesh.vertices.size(), 0);
    for (usize v = 0; v < mesh.vertices.size(); ++v) out[v] = open[place[v]];
    return out;
}

std::optional<TrunkSection> break_section(const TriangleMesh& trunk, const TrunkSection& cut, std::vector<float> limbs) {
    if (!usable(cut)) return std::nullopt;
    float top = -std::numeric_limits<float>::infinity();
    for (const Vertex& v : trunk.vertices) top = std::max(top, v.position.y);
    const float foot = cut.center.y;
    // (Each part longer than it is thick: what falls is a capsule.)
    const float low = foot + std::max(4.0f * cut.radius, 0.6f);
    float high = k_break_share * top;
    std::sort(limbs.begin(), limbs.end());
    const usize under = static_cast<usize>(k_break_limbs * static_cast<float>(limbs.size()));
    if (under < limbs.size()) high = std::min(high, limbs[under]);
    if (!std::isfinite(top) || !(high > low)) return std::nullopt;
    // Up the trunk a little at a time, from where it was cut: it leans, and is not looked for about
    // the foot's axis. The highest fit one is it.
    std::optional<TrunkSection> best;
    constexpr u32 k_looks = 8;
    TrunkSection under_it = cut;
    float slimmest = cut.radius;
    for (u32 k = 1; k <= k_looks; ++k) {
        // (The last exactly at it: what grows from there is the crown's.)
        const float y = k == k_looks ? high : foot + (high - foot) * static_cast<float>(k) / static_cast<float>(k_looks);
        bool alone = false;
        // (Again about where it was found until that stays: from beside it, only its near side is.)
        TrunkSection at;
        for (u32 pass = 0; pass < 4; ++pass) {
            const Vec3 from = under_it.center;
            at = trunk_section(trunk, y, 6.0f * cut.radius + 0.5f, under_it, &alone);
            if (!usable(at)) break;
            under_it = at;
            if (std::fabs(at.center.x - from.x) < 0.02f * at.radius && std::fabs(at.center.z - from.z) < 0.02f * at.radius) break;
        }
        if (!usable(at)) break; // (lost it)
        // (Wider than under it: it swells where it is about to fork, or two limbs passed as one.)
        if (alone && y >= low && at.radius >= 0.25f * cut.radius && at.radius <= 1.03f * slimmest) best = at;
        slimmest = std::min(slimmest, at.radius);
    }
    return best;
}

BreakMeshes make_break_meshes(const TriangleMesh& trunk, const TrunkSection& cut, std::vector<float> limbs) {
    BreakMeshes out;
    const std::optional<TrunkSection> at = break_section(trunk, cut, std::move(limbs));
    if (!at) return out;
    const float inf = std::numeric_limits<float>::infinity();
    out.at = *at;
    out.butt = slice_mesh(trunk, cut.center.y, at->center.y);
    out.crown = slice_mesh(trunk, at->center.y, inf);
    out.butt_splinters = make_splinters(*at, true);
    out.crown_splinters = make_splinters(*at, false);
    out.ok = !out.butt.indices.empty() && !out.crown.indices.empty() && !out.butt_splinters.indices.empty() && !out.crown_splinters.indices.empty();
    return out;
}

ChopMeshes make_chop_meshes(const TriangleMesh& trunk, float height, float notch, u32 stages) {
    ChopMeshes out;
    if (!std::isfinite(height) || !std::isfinite(notch) || !(notch > 0.0f) || stages < 2 || stages > 255) return out;
    out.cut = trunk_section(trunk, height);
    out.over = trunk_section(trunk, height + notch);
    if (!usable(out.cut) || !usable(out.over)) return out;
    const float inf = std::numeric_limits<float>::infinity();
    out.stump = slice_mesh(trunk, -inf, height);
    out.top = slice_mesh(trunk, height, inf);
    out.open = out.stump;
    append(out.open, slice_mesh(trunk, height + notch, inf));
    if (out.stump.indices.empty() || out.top.indices.empty()) return out;
    out.stump_face = make_cut_face(out.cut, true);
    out.top_face = make_cut_face(out.cut, false);
    out.stump_splinters = make_splinters(out.cut, true);
    out.top_splinters = make_splinters(out.cut, false);
    // One set of notches, turned to where the blows came from, only for a trunk a made-up ring
    // stands in for unseen: round, and its bark in the band nowhere off the ring by more than a
    // hundredth of its radius. (A Fab maple's trunk passed as round, and the ring showed round it
    // as a collar with a step at its top: the owner's machine, 2026-12-23.) Any other keeps its own
    // bark, a set for each way the notch opens.
    const TriangleMesh band = slice_mesh(trunk, height, height + notch);
    bool ring = round_enough(out.cut) && round_enough(out.over);
    for (usize v = 0; ring && v < band.vertices.size(); ++v) {
        const Vec3& p = band.vertices[v].position;
        const float t = std::clamp((p.y - height) / notch, 0.0f, 1.0f);
        const Vec3 c = lerp(out.cut.center, out.over.center, t);
        const float dx = p.x - c.x, dz = p.z - c.z;
        const float far = std::sqrt(dx * dx + dz * dz);
        const float angle = std::atan2(dx, dz);
        const float r0 = out.cut.reach(angle);
        const float on_ring = r0 + (out.over.reach(angle) - r0) * t;
        if (far > 1.6f * out.cut.radius) continue; // (a branch passing by)
        ring = std::fabs(far - on_ring) <= 0.01f * out.cut.radius;
    }
    out.turns = ring ? 1 : k_chop_turns;
    for (u32 turn = 0; turn < out.turns; ++turn) {
        const float yaw = 2.0f * k_pi * static_cast<float>(turn) / static_cast<float>(out.turns);
        for (u32 stage = 1; stage < stages; ++stage) {
            // A trunk that is not round keeps its own bark round the notch (its shape, its
            // texture's lie): a ring made up for it stood out past the bark as a collar, with
            // a seam above and below. A round one's ring is turned to any yaw, so it stays made.
            out.notches.push_back(out.turns > 1 ? make_notch(band, out.cut, out.over, stage, stages, k_chop_sides, yaw)
                                                : make_notch(out.cut, out.over, stage, stages, k_chop_sides, yaw));
        }
    }
    out.ok = true;
    return out;
}

} // namespace giant::geometry
