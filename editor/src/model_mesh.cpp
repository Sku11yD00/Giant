#include "model_mesh.h"

#include "giant/geometry/mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <numeric>
#include <unordered_map>

namespace giant::editor {

using world::Model;
using world::ModelFace;

namespace {

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}
u64 bits(float f) {
    u32 b = 0;
    std::memcpy(&b, &f, sizeof b);
    return b;
}

u64 edge_key(u32 a, u32 b) { return (static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b); }
u64 directed(u32 a, u32 b) { return (static_cast<u64>(a) << 32) | b; }

// Which face has each directed edge (a -> b), and at which corner (a's).
struct EdgeFace {
    u32 face = 0;
    u32 corner = 0;
};
std::unordered_map<u64, EdgeFace> directed_edges(const Model& m) {
    std::unordered_map<u64, EdgeFace> out;
    out.reserve(m.faces.size() * 4);
    for (u32 f = 0; f < m.faces.size(); ++f) {
        const auto& c = m.faces[f].corners;
        for (u32 i = 0; i < c.size(); ++i) out[directed(c[i], c[(i + 1) % c.size()])] = {f, i};
    }
    return out;
}

// Points no face uses dropped, the rest renumbered in order.
void drop_unused(Model& m) {
    std::vector<u32> used(m.points.size(), 0);
    for (const ModelFace& f : m.faces) {
        for (const u32 c : f.corners) used[c] = 1;
    }
    std::vector<u32> to(m.points.size(), 0);
    u32 next = 0;
    for (usize i = 0; i < m.points.size(); ++i) {
        if (used[i] == 0) continue;
        to[i] = next;
        m.points[next++] = m.points[i];
    }
    m.points.resize(next);
    for (ModelFace& f : m.faces) {
        for (u32& c : f.corners) c = to[c];
    }
}

// Colours no face uses let go.
void drop_unused_colours(Model& m) {
    std::vector<u8> used(m.colours.size(), 0);
    for (const ModelFace& f : m.faces) used[f.colour] = 1;
    std::vector<u8> to(m.colours.size(), 0);
    u8 next = 0;
    for (usize i = 0; i < m.colours.size(); ++i) {
        if (used[i] == 0 && !(i == 0 && next == 0 && std::none_of(used.begin(), used.end(), [](u8 u) { return u != 0; }))) continue;
        to[i] = next;
        m.colours[next++] = m.colours[i];
    }
    if (next == 0) next = 1; // (keep one: a model with no faces still has its colour)
    m.colours.resize(next);
    for (ModelFace& f : m.faces) f.colour = to[f.colour];
}

// Corners that follow each other at one place joined; a face left with fewer than three, or with a corner
// twice, goes.
void clean_faces(Model& m) {
    std::vector<ModelFace> kept;
    kept.reserve(m.faces.size());
    for (ModelFace& f : m.faces) {
        std::vector<u32> c;
        c.reserve(f.corners.size());
        for (const u32 p : f.corners) {
            if (c.empty() || c.back() != p) c.push_back(p);
        }
        while (c.size() > 1 && c.front() == c.back()) c.pop_back();
        if (c.size() < 3) continue;
        std::vector<u32> sorted = c;
        std::sort(sorted.begin(), sorted.end());
        if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) continue;
        f.corners = std::move(c);
        kept.push_back(std::move(f));
    }
    m.faces = std::move(kept);
}

std::string check_faces(const Model& m, std::span<const u32> faces) {
    if (faces.empty()) return "name one face or more";
    for (const u32 f : faces) {
        if (f >= m.faces.size()) return "there is no face " + std::to_string(f) + " (the model has " + std::to_string(m.faces.size()) + ")";
    }
    return {};
}
std::string check_points(const Model& m, std::span<const u32> points) {
    if (points.empty()) return "name one point or more";
    for (const u32 p : points) {
        if (p >= m.points.size()) return "there is no point " + std::to_string(p) + " (the model has " + std::to_string(m.points.size()) + ")";
    }
    return {};
}
std::vector<u32> unique(std::span<const u32> list) {
    std::vector<u32> out(list.begin(), list.end());
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// The edit's end: the model checked (a faulty edit is not kept).
std::string finish(Model& m, const Model& before) {
    clean_faces(m);
    drop_unused(m);
    drop_unused_colours(m);
    if (m.points.size() > world::k_max_model_points || m.faces.size() > world::k_max_model_faces) {
        m = before;
        return "that would make the model too big (at most " + std::to_string(world::k_max_model_faces) + " faces)";
    }
    if (std::string bad = world::model_problem(m); !bad.empty()) {
        m = before;
        return bad;
    }
    return {};
}

// A face's corners where they stand, in 2D on its own plane (for ear clipping and the inside test).
struct Flat {
    std::vector<float> x, y;
};
Flat flatten(const Model& m, const ModelFace& f, const Vec3& normal) {
    // (Two directions across the normal: any, as long as they turn the same way as it.)
    const Vec3 n = normalize_or_zero(normal);
    const Vec3 a = std::fabs(n.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    const Vec3 u = normalize_or_zero(cross(a, n));
    const Vec3 v = cross(n, u);
    Flat out;
    for (const u32 c : f.corners) {
        out.x.push_back(dot(m.points[c], u));
        out.y.push_back(dot(m.points[c], v));
    }
    return out;
}

float cross2(float ax, float ay, float bx, float by) { return ax * by - ay * bx; }

// Ear clipping of a face seen from its outside (counter-clockwise in `flat`): triangles by corner index.
std::vector<std::array<u32, 3>> ears(const Flat& flat) {
    const usize n = flat.x.size();
    std::vector<std::array<u32, 3>> out;
    if (n < 3) return out;
    if (n == 3) return {{0, 1, 2}};
    std::vector<u32> left(n);
    std::iota(left.begin(), left.end(), 0u);
    const auto convex = [&](u32 a, u32 b, u32 c) {
        return cross2(flat.x[b] - flat.x[a], flat.y[b] - flat.y[a], flat.x[c] - flat.x[b], flat.y[c] - flat.y[b]) > 1e-12f;
    };
    const auto inside = [&](u32 p, u32 a, u32 b, u32 c) {
        const float d1 = cross2(flat.x[b] - flat.x[a], flat.y[b] - flat.y[a], flat.x[p] - flat.x[a], flat.y[p] - flat.y[a]);
        const float d2 = cross2(flat.x[c] - flat.x[b], flat.y[c] - flat.y[b], flat.x[p] - flat.x[b], flat.y[p] - flat.y[b]);
        const float d3 = cross2(flat.x[a] - flat.x[c], flat.y[a] - flat.y[c], flat.x[p] - flat.x[c], flat.y[p] - flat.y[c]);
        return d1 >= 0.0f && d2 >= 0.0f && d3 >= 0.0f;
    };
    usize guard = n * n + 8;
    usize i = 0;
    while (left.size() > 3 && guard-- > 0) {
        const usize k = left.size();
        const u32 a = left[(i + k - 1) % k], b = left[i % k], c = left[(i + 1) % k];
        bool ear = convex(a, b, c);
        for (usize j = 0; ear && j < k; ++j) {
            const u32 p = left[j];
            if (p != a && p != b && p != c && inside(p, a, b, c)) ear = false;
        }
        if (ear) {
            out.push_back({a, b, c});
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(i % k));
            i = i % left.size();
        } else {
            i = (i + 1) % k;
        }
    }
    if (left.size() == 3) {
        out.push_back({left[0], left[1], left[2]});
    } else {
        // (Not simple: a fan, so nothing is lost.)
        out.clear();
        for (u32 j = 1; j + 1 < n; ++j) out.push_back({0, j, j + 1});
    }
    return out;
}

bool convex_face(const Model& m, const std::vector<u32>& corners, const Vec3& normal) {
    const usize n = corners.size();
    if (n < 3) return false;
    for (usize i = 0; i < n; ++i) {
        const Vec3 a = m.points[corners[i]], b = m.points[corners[(i + 1) % n]], c = m.points[corners[(i + 2) % n]];
        if (dot(cross(b - a, c - b), normal) < -1e-7f) return false;
    }
    std::vector<u32> sorted = corners;
    std::sort(sorted.begin(), sorted.end());
    return std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end();
}

u8 colour_index(Model& m, const Vec3& colour, std::string& why) {
    for (usize i = 0; i < m.colours.size(); ++i) {
        const Vec3 d = m.colours[i] - colour;
        if (std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z) < 1e-4f) return static_cast<u8>(i);
    }
    drop_unused_colours(m);
    if (m.colours.size() >= world::k_max_model_colours) {
        why = "a model has at most " + std::to_string(world::k_max_model_colours) + " colours";
        return 0;
    }
    m.colours.push_back(colour);
    return static_cast<u8>(m.colours.size() - 1);
}

} // namespace

std::string model_path(const Model& model) {
    u64 h = 0x6a09e667f3bcc909ull;
    h = mix(h, model.points.size());
    for (const Vec3& p : model.points) h = mix(mix(mix(h, bits(p.x)), bits(p.y)), bits(p.z));
    h = mix(h, model.faces.size());
    for (const ModelFace& f : model.faces) {
        h = mix(h, f.corners.size() | (static_cast<u64>(f.colour) << 32));
        for (const u32 c : f.corners) h = mix(h, c);
    }
    for (const Vec3& c : model.colours) h = mix(mix(mix(h, bits(c.x)), bits(c.y)), bits(c.z));
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    return std::string(k_model_prefix) + model.name + "/" + hex;
}

bool is_model_path(std::string_view path) { return path.starts_with(k_model_prefix); }

std::optional<std::string> model_name_of_path(std::string_view path) {
    if (!is_model_path(path)) return std::nullopt;
    path.remove_prefix(k_model_prefix.size());
    const usize slash = path.rfind('/');
    if (slash == std::string_view::npos || slash == 0 || path.size() - slash - 1 != 16) return std::nullopt;
    return std::string(path.substr(0, slash));
}

std::string model_part_name(usize colour) { return "Colour " + std::to_string(colour + 1); }

Vec3 face_normal(const Model& m, const ModelFace& f) {
    Vec3 n{};
    const usize k = f.corners.size();
    for (usize i = 0; i < k; ++i) {
        const Vec3 a = m.points[f.corners[i]], b = m.points[f.corners[(i + 1) % k]];
        n.x += (a.y - b.y) * (a.z + b.z);
        n.y += (a.z - b.z) * (a.x + b.x);
        n.z += (a.x - b.x) * (a.y + b.y);
    }
    return n;
}

Vec3 face_centre(const Model& m, const ModelFace& f) {
    Vec3 c{};
    for (const u32 p : f.corners) c = c + m.points[p];
    return f.corners.empty() ? c : c * (1.0f / static_cast<float>(f.corners.size()));
}

float face_area(const Model& m, const ModelFace& f) { return length(face_normal(m, f)) * 0.5f; }

std::vector<ModelEdge> model_edges(const Model& m) {
    std::vector<ModelEdge> out;
    std::unordered_map<u64, u8> seen;
    seen.reserve(m.faces.size() * 4);
    for (const ModelFace& f : m.faces) {
        const usize k = f.corners.size();
        for (usize i = 0; i < k; ++i) {
            const u32 a = f.corners[i], b = f.corners[(i + 1) % k];
            if (seen.emplace(edge_key(a, b), 1).second) out.push_back({std::min(a, b), std::max(a, b)});
        }
    }
    return out;
}

std::vector<u32> points_of(const Model& m, std::span<const u32> faces, std::span<const ModelEdge> edges, std::span<const u32> points) {
    std::vector<u32> out;
    for (const u32 f : faces) {
        if (f < m.faces.size()) out.insert(out.end(), m.faces[f].corners.begin(), m.faces[f].corners.end());
    }
    for (const ModelEdge& e : edges) out.insert(out.end(), e.begin(), e.end());
    out.insert(out.end(), points.begin(), points.end());
    out.erase(std::remove_if(out.begin(), out.end(), [&](u32 p) { return p >= m.points.size(); }), out.end());
    return unique(out);
}

geometry::ImportResult model_import(const Model& model, std::vector<u32>* face_of) {
    geometry::ImportResult r;
    geometry::TriangleMesh& mesh = r.mesh;
    std::vector<u16> colour_material(model.colours.size(), geometry::k_default_material);
    if (face_of != nullptr) face_of->clear();
    for (u32 fi = 0; fi < model.faces.size(); ++fi) {
        const ModelFace& f = model.faces[fi];
        const Vec3 raw = face_normal(model, f);
        if (length(raw) < 1e-10f) continue; // (no area)
        const Vec3 n = normalize_or_zero(raw);
        const Flat flat = flatten(model, f, n);
        const std::vector<std::array<u32, 3>> tris = ears(flat);
        if (colour_material[f.colour] == geometry::k_default_material) {
            colour_material[f.colour] = static_cast<u16>(r.materials.size());
            geometry::ImportedMaterial mat;
            mat.name = model_part_name(f.colour);
            mat.base_color = model.colours[f.colour];
            mat.roughness = 0.9f;
            mat.metallic = 0.0f;
            r.materials.push_back(std::move(mat));
        }
        const u32 base = static_cast<u32>(mesh.vertices.size());
        const Vec3 a{std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)};
        for (const u32 c : f.corners) {
            geometry::Vertex v;
            v.position = model.points[c];
            v.normal = n;
            // (Metres of its own space, by the way it faces: the grid tiles alike on every face. v runs down.)
            const Vec3 p = v.position;
            if (a.y >= a.x && a.y >= a.z) v.uv = {p.x, n.y > 0.0f ? p.z : -p.z};
            else if (a.x >= a.z) v.uv = {n.x > 0.0f ? -p.z : p.z, -p.y};
            else v.uv = {n.z > 0.0f ? p.x : -p.x, -p.y};
            mesh.vertices.push_back(v);
        }
        const u16 material = colour_material[f.colour];
        for (const auto& t : tris) {
            mesh.indices.insert(mesh.indices.end(), {base + t[0], base + t[1], base + t[2]});
            r.triangle_materials.push_back(material);
            r.materials[material].triangles += 1;
            if (face_of != nullptr) face_of->push_back(fi);
        }
    }
    geometry::generate_tangents(mesh);
    r.has_uvs = true;
    return r;
}

namespace {

// The faces a mesh was made with that gives each corners of its own: its triangles joined where they share two
// of them and lie in one plane (a cylinder's side is one strip of shared corners, each pane a face), each face
// the one line round its triangles. What has more than one such line, or one that meets itself, stays triangles.
std::vector<world::ModelFace> faces_as_made(const Model& m, const geometry::TriangleMesh& mesh, const std::vector<u32>& point_of) {
    const u32 count = static_cast<u32>(mesh.indices.size() / 3);
    std::vector<u32> up(count);
    for (u32 t = 0; t < count; ++t) up[t] = t;
    const auto of = [&up](u32 t) {
        while (up[t] != t) t = up[t] = up[up[t]];
        return t;
    };
    std::unordered_map<u64, u32> edge_of; // a directed edge of two corners -> its triangle
    std::vector<Vec3> normals(count);
    for (u32 t = 0; t < count; ++t) {
        const u32* c = &mesh.indices[static_cast<usize>(t) * 3];
        for (usize k = 0; k < 3; ++k) edge_of.emplace(directed(c[k], c[(k + 1) % 3]), t);
        const Vec3 a = m.points[point_of[c[0]]];
        normals[t] = normalize_or_zero(cross(m.points[point_of[c[1]]] - a, m.points[point_of[c[2]]] - a));
    }
    for (u32 t = 0; t < count; ++t) {
        const u32* c = &mesh.indices[static_cast<usize>(t) * 3];
        for (usize k = 0; k < 3; ++k) {
            const auto across = edge_of.find(directed(c[(k + 1) % 3], c[k]));
            if (across == edge_of.end() || dot(normals[t], normals[across->second]) < 0.999f) continue;
            const u32* o = &mesh.indices[static_cast<usize>(across->second) * 3];
            // Lit alike all over, one flat face. Else of a round side: its panes meet where both ends are lit alike,
            // and only what crosses a pane joins. (However wide and flat: its panes turn by next to nothing there.)
            const auto lit = [&](u32 corner) { return mesh.vertices[corner].normal; };
            bool alike = true;
            for (usize j = 0; j < 3; ++j) alike = alike && lit(c[j]) == lit(c[0]) && lit(o[j]) == lit(c[0]);
            if (!alike && lit(c[k]) == lit(c[(k + 1) % 3])) continue;
            const Vec3 from = m.points[point_of[c[0]]];
            bool flat = true;
            for (usize j = 0; j < 3; ++j) {
                const Vec3 d = m.points[point_of[o[j]]] - from;
                flat = flat && std::fabs(dot(d, normals[t])) < 1e-5f + 1e-6f * length(d);
            }
            if (flat) up[of(t)] = of(across->second);
        }
    }
    std::map<u32, std::vector<u32>> groups;
    for (u32 t = 0; t < count; ++t) groups[of(t)].push_back(t);
    std::vector<world::ModelFace> faces;
    for (const auto& [first, triangles] : groups) {
        std::map<u32, u32> after; // along the border: a corner -> the next
        bool one = true;
        for (const u32 t : triangles) {
            const u32* c = &mesh.indices[static_cast<usize>(t) * 3];
            for (usize k = 0; k < 3; ++k) {
                const u32 a = c[k], b = c[(k + 1) % 3];
                const auto back = edge_of.find(directed(b, a));
                if (back != edge_of.end() && of(back->second) == first) continue;
                one = after.emplace(a, b).second && one;
            }
        }
        world::ModelFace f;
        if (one && after.size() >= 3 && after.size() <= world::k_max_face_corners) {
            u32 at = after.begin()->first;
            do {
                f.corners.push_back(point_of[at]);
                const auto next = after.find(at);
                one = next != after.end();
                if (one) at = next->second;
            } while (one && at != after.begin()->first && f.corners.size() <= after.size());
            std::vector<u32> sorted = f.corners;
            std::sort(sorted.begin(), sorted.end());
            one = one && f.corners.size() == after.size() && std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end();
        } else {
            one = false;
        }
        if (one) {
            faces.push_back(std::move(f));
            continue;
        }
        for (const u32 t : triangles) {
            const u32* c = &mesh.indices[static_cast<usize>(t) * 3];
            world::ModelFace triangle;
            triangle.corners = {point_of[c[0]], point_of[c[1]], point_of[c[2]]};
            faces.push_back(std::move(triangle));
        }
    }
    return faces;
}

} // namespace

world::Model model_from_mesh(std::string name, const geometry::TriangleMesh& mesh, const Vec3& colour, bool own_corners) {
    Model m;
    m.name = std::move(name);
    m.colours = {colour};
    // Points at one place (to a tenth of a millimetre) joined.
    std::map<std::array<i64, 3>, u32> at;
    std::vector<u32> point_of(mesh.vertices.size());
    for (usize i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 p = mesh.vertices[i].position;
        const std::array<i64, 3> key{std::llround(p.x * 1e4), std::llround(p.y * 1e4), std::llround(p.z * 1e4)};
        const auto [it, made] = at.emplace(key, static_cast<u32>(m.points.size()));
        if (made) m.points.push_back(p);
        point_of[i] = it->second;
    }
    if (own_corners) {
        m.faces = faces_as_made(m, mesh, point_of);
        clean_faces(m);
        drop_unused(m);
        return m;
    }
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        ModelFace f;
        f.corners = {point_of[mesh.indices[t]], point_of[mesh.indices[t + 1]], point_of[mesh.indices[t + 2]]};
        m.faces.push_back(std::move(f));
    }
    clean_faces(m);
    // Neighbours in one plane joined while the face stays convex, over and over until none can be.
    for (bool joined = true; joined;) {
        joined = false;
        std::vector<Vec3> normals(m.faces.size());
        for (usize f = 0; f < m.faces.size(); ++f) normals[f] = normalize_or_zero(face_normal(m, m.faces[f]));
        std::vector<u8> gone(m.faces.size(), 0), touched(m.faces.size(), 0);
        const auto edges = directed_edges(m);
        for (u32 fa = 0; fa < m.faces.size(); ++fa) {
            if (gone[fa] != 0 || touched[fa] != 0) continue;
            const auto& ca = m.faces[fa].corners;
            for (u32 i = 0; i < ca.size(); ++i) {
                const u32 u = ca[i], v = ca[(i + 1) % ca.size()];
                const auto across = edges.find(directed(v, u));
                if (across == edges.end()) continue;
                const u32 fb = across->second.face;
                if (fb == fa || gone[fb] != 0 || touched[fb] != 0) continue;
                if (dot(normals[fa], normals[fb]) < 0.99999f) continue;
                const Vec3 ca_p = m.points[ca[0]];
                if (std::fabs(dot(m.points[m.faces[fb].corners[0]] - ca_p, normals[fa])) > 1e-5f) continue;
                const auto& cb = m.faces[fb].corners;
                const u32 j = across->second.corner; // cb[j] = v, cb[j + 1] = u
                std::vector<u32> merged;
                for (usize s = 0; s < ca.size(); ++s) merged.push_back(ca[(i + 1 + s) % ca.size()]); // v ... u
                for (usize s = 2; s < cb.size(); ++s) merged.push_back(cb[(j + s) % cb.size()]);       // after u ... before v
                if (!convex_face(m, merged, normals[fa])) continue;
                m.faces[fa].corners = std::move(merged);
                gone[fb] = 1;
                touched[fa] = 1;
                joined = true;
                break;
            }
        }
        if (!joined) break;
        std::vector<ModelFace> kept;
        for (usize f = 0; f < m.faces.size(); ++f) {
            if (gone[f] == 0) kept.push_back(std::move(m.faces[f]));
        }
        m.faces = std::move(kept);
    }
    // Corners in the middle of a straight side dropped (a face joined from two leaves one) where no other face uses them.
    {
        std::vector<u32> uses(m.points.size(), 0);
        for (const ModelFace& f : m.faces) {
            for (const u32 c : f.corners) ++uses[c];
        }
        for (ModelFace& f : m.faces) {
            std::vector<u32> c = f.corners;
            for (usize i = 0; i < c.size() && c.size() > 3;) {
                const usize k = c.size();
                const Vec3 a = m.points[c[(i + k - 1) % k]], b = m.points[c[i]], d = m.points[c[(i + 1) % k]];
                if (uses[c[i]] == 1 && length(cross(b - a, d - b)) < 1e-9f && dot(b - a, d - b) > 0.0f) {
                    c.erase(c.begin() + static_cast<std::ptrdiff_t>(i));
                } else {
                    ++i;
                }
            }
            f.corners = std::move(c);
        }
    }
    drop_unused(m);
    return m;
}

std::vector<ModelEdge> edge_ring(const Model& m, const ModelEdge& edge) {
    std::vector<ModelEdge> out{edge};
    const auto edges = directed_edges(m);
    std::unordered_map<u64, u8> seen{{edge_key(edge[0], edge[1]), 1}};
    for (const bool forward : {true, false}) {
        u32 a = forward ? edge[0] : edge[1], b = forward ? edge[1] : edge[0];
        for (usize guard = 0; guard < m.faces.size() + 1; ++guard) {
            const auto it = edges.find(directed(a, b));
            if (it == edges.end()) break;
            const auto& c = m.faces[it->second.face].corners;
            if (c.size() != 4) break;
            const u32 i = it->second.corner;
            const u32 z = c[(i + 2) % 4], w = c[(i + 3) % 4];
            if (!seen.emplace(edge_key(z, w), 1).second) break;
            out.push_back({w, z});
            // The face beyond the far edge has it as w -> z.
            a = w;
            b = z;
        }
    }
    return out;
}

std::vector<ModelEdge> edge_loop(const Model& m, const ModelEdge& edge) {
    // Each point's faces, to find where four quads meet.
    std::vector<ModelEdge> out{edge};
    const auto edges = directed_edges(m);
    std::unordered_map<u64, u8> seen{{edge_key(edge[0], edge[1]), 1}};
    // From a -> b on, through b: the edge across from a->b at b in a valence-4 quad fan.
    for (const bool forward : {true, false}) {
        u32 a = forward ? edge[0] : edge[1], b = forward ? edge[1] : edge[0];
        for (usize guard = 0; guard < m.points.size() + 1; ++guard) {
            // Round b: a -> b in face F; in F the next corner after b is c1 (edge b -> c1); the face across b -> c1
            // (c1 -> b) continues: its corner after b is the next spoke. Four spokes: the one opposite a.
            u32 spoke = a;
            std::vector<u32> spokes;
            bool closed = false;
            for (usize turn = 0; turn < 8; ++turn) {
                const auto it = edges.find(directed(spoke, b));
                if (it == edges.end()) break;
                const auto& c = m.faces[it->second.face].corners;
                const u32 next = c[(it->second.corner + 2) % c.size()];
                if (c.size() != 4) break;
                spokes.push_back(next);
                if (next == a) {
                    closed = true;
                    break;
                }
                spoke = next;
            }
            // spokes ran a -> s1 -> s2 -> s3 -> a when four quads meet at b.
            if (!closed || spokes.size() != 4) break;
            const u32 across = spokes[1];
            if (!seen.emplace(edge_key(b, across), 1).second) break;
            out.push_back({b, across});
            a = b;
            b = across;
        }
    }
    return out;
}

std::string move_points(Model& m, std::span<const u32> points, const Vec3& offset) {
    return transform_points(m, points, {}, Quat{}, {1, 1, 1}, offset);
}

std::string transform_points(Model& m, std::span<const u32> points, const Vec3& centre, const Quat& turn, const Vec3& scale, const Vec3& offset) {
    if (std::string bad = check_points(m, points); !bad.empty()) return bad;
    for (const float v : {scale.x, scale.y, scale.z}) {
        if (!std::isfinite(v) || std::fabs(v) < 1e-4f) return "a scale must not be 0";
    }
    const Model before = m;
    // Mirrored (an odd number of sizes below 0): faces wholly made of moved points turn back round to face out.
    if (scale.x * scale.y * scale.z < 0.0f) {
        std::vector<u8> moving(m.points.size(), 0);
        for (const u32 p : points) moving[p] = 1;
        for (ModelFace& f : m.faces) {
            if (std::all_of(f.corners.begin(), f.corners.end(), [&](u32 c) { return moving[c] != 0; })) std::reverse(f.corners.begin(), f.corners.end());
        }
    }
    for (const u32 p : unique(points)) {
        const Vec3 d = m.points[p] - centre;
        m.points[p] = centre + rotate(turn, Vec3{d.x * scale.x, d.y * scale.y, d.z * scale.z}) + offset;
    }
    return finish(m, before);
}

std::string extrude_faces(Model& m, std::span<const u32> faces_in, float by, std::vector<u32>* faces_out) {
    if (std::string bad = check_faces(m, faces_in); !bad.empty()) return bad;
    if (!std::isfinite(by)) return "by must be a number";
    const Model before = m;
    const std::vector<u32> faces = unique(faces_in);
    std::vector<u8> picked(m.faces.size(), 0);
    Vec3 dir{};
    for (const u32 f : faces) {
        picked[f] = 1;
        dir = dir + face_normal(m, m.faces[f]);
    }
    if (length(dir) < 1e-9f) {
        // (Faces that cancel out, a whole closed shape: each its own way would tear it; out from the middle.)
        dir = {0, 1, 0};
    }
    dir = normalize_or_zero(dir);
    // The region's border: its edges that no other picked face has the other way.
    std::unordered_map<u64, u8> inside;
    for (const u32 f : faces) {
        const auto& c = m.faces[f].corners;
        for (usize i = 0; i < c.size(); ++i) inside[directed(c[i], c[(i + 1) % c.size()])] = 1;
    }
    std::unordered_map<u32, u32> copy; // old point -> the moved one
    for (const u32 f : faces) {
        for (const u32 p : m.faces[f].corners) {
            if (copy.contains(p)) continue;
            copy[p] = static_cast<u32>(m.points.size());
            m.points.push_back(m.points[p] + dir * by);
        }
    }
    std::vector<ModelFace> walls;
    for (const u32 f : faces) {
        const auto& c = m.faces[f].corners;
        for (usize i = 0; i < c.size(); ++i) {
            const u32 u = c[i], v = c[(i + 1) % c.size()];
            if (inside.contains(directed(v, u))) continue;
            ModelFace wall;
            wall.corners = {u, v, copy[v], copy[u]};
            wall.colour = m.faces[f].colour;
            walls.push_back(std::move(wall));
        }
    }
    for (const u32 f : faces) {
        for (u32& p : m.faces[f].corners) p = copy[p];
    }
    m.faces.insert(m.faces.end(), walls.begin(), walls.end());
    // (finish keeps faces in order: the picked ones keep their numbers until points are dropped, which only
    // renumbers points.)
    if (std::string bad = finish(m, before); !bad.empty()) return bad;
    if (faces_out != nullptr) *faces_out = faces;
    return {};
}

std::string inset_faces(Model& m, std::span<const u32> faces_in, float by, std::vector<u32>* faces_out) {
    if (std::string bad = check_faces(m, faces_in); !bad.empty()) return bad;
    if (!std::isfinite(by) || by <= 0.0f) return "by must be more than 0 metres";
    const Model before = m;
    const std::vector<u32> faces = unique(faces_in);
    for (const u32 f : faces) {
        const std::vector<u32> c = m.faces[f].corners;
        const usize k = c.size();
        const Vec3 n = normalize_or_zero(face_normal(m, m.faces[f]));
        if (length(n) < 0.5f) continue;
        std::vector<u32> inner(k);
        for (usize i = 0; i < k; ++i) {
            const Vec3 prev = m.points[c[(i + k - 1) % k]], here = m.points[c[i]], next = m.points[c[(i + 1) % k]];
            const Vec3 in_a = normalize_or_zero(cross(n, here - prev)), in_b = normalize_or_zero(cross(n, next - here));
            const float bend = 1.0f + dot(in_a, in_b);
            const Vec3 shift = bend > 1e-3f ? (in_a + in_b) * (by / bend) : in_a * by;
            inner[i] = static_cast<u32>(m.points.size());
            m.points.push_back(here + shift);
        }
        // (Too deep: the inner face's sides run back the other way, or it has no size.)
        ModelFace middle{inner, m.faces[f].colour};
        bool turned = false;
        for (usize i = 0; i < k; ++i) {
            const Vec3 outer_side = m.points[c[(i + 1) % k]] - m.points[c[i]];
            const Vec3 inner_side = m.points[inner[(i + 1) % k]] - m.points[inner[i]];
            if (dot(outer_side, inner_side) <= 1e-9f) turned = true;
        }
        if (turned || dot(face_normal(m, middle), n) <= 0.0f) {
            m = before;
            return "an inset of " + std::to_string(by) + " m is deeper than face " + std::to_string(f) + " is wide";
        }
        for (usize i = 0; i < k; ++i) {
            ModelFace ring;
            ring.corners = {c[i], c[(i + 1) % k], inner[(i + 1) % k], inner[i]};
            ring.colour = m.faces[f].colour;
            m.faces.push_back(std::move(ring));
        }
        m.faces[f] = std::move(middle);
    }
    if (std::string bad = finish(m, before); !bad.empty()) return bad;
    if (faces_out != nullptr) *faces_out = faces;
    return {};
}

std::string bevel_faces(Model& m, std::span<const u32> faces, float by, std::vector<u32>* faces_out) {
    const Model before = m;
    std::vector<u32> middles;
    if (std::string bad = inset_faces(m, faces, by, &middles); !bad.empty()) return bad;
    // Each middle raised `by` along its own normal: the ring round it leans from the old edge up to it (a chamfer).
    for (const u32 f : middles) {
        const Vec3 n = normalize_or_zero(face_normal(m, m.faces[f]));
        for (const u32 p : m.faces[f].corners) m.points[p] = m.points[p] + n * by;
    }
    if (std::string bad = finish(m, before); !bad.empty()) return bad;
    if (faces_out != nullptr) *faces_out = middles;
    return {};
}

std::string loop_cut(Model& m, const ModelEdge& edge, float at, u32 cuts) {
    if (edge[0] >= m.points.size() || edge[1] >= m.points.size() || edge[0] == edge[1]) return "no such edge";
    if (cuts == 0 || cuts > 64) return "cuts must be 1 to 64";
    if (cuts == 1 && (!std::isfinite(at) || at <= 0.0f || at >= 1.0f)) return "at must be between 0 and 1";
    const Model before = m;
    const auto edges = directed_edges(m);
    if (!edges.contains(directed(edge[0], edge[1])) && !edges.contains(directed(edge[1], edge[0]))) {
        return "points " + std::to_string(edge[0]) + " and " + std::to_string(edge[1]) + " are no edge";
    }
    std::vector<float> fractions;
    if (cuts == 1) fractions.push_back(at);
    else {
        for (u32 i = 1; i <= cuts; ++i) fractions.push_back(static_cast<float>(i) / static_cast<float>(cuts + 1));
    }
    // The cut points on each edge of the ring: keyed by the directed edge (from the side the fraction counts from).
    std::unordered_map<u64, std::vector<u32>> cut_points;
    const auto points_on = [&](u32 from, u32 to) -> std::vector<u32> {
        if (const auto it = cut_points.find(directed(from, to)); it != cut_points.end()) return it->second;
        if (const auto it = cut_points.find(directed(to, from)); it != cut_points.end()) {
            std::vector<u32> back = it->second;
            std::reverse(back.begin(), back.end());
            return back;
        }
        std::vector<u32> made;
        for (const float f : fractions) {
            made.push_back(static_cast<u32>(m.points.size()));
            m.points.push_back(m.points[from] + (m.points[to] - m.points[from]) * f);
        }
        cut_points[directed(from, to)] = made;
        return made;
    };
    // Walk the ring: each quad met gets cut, (x -> y) the edge it was entered by, from the side `at` counts.
    std::vector<u8> done(m.faces.size(), 0);
    std::vector<u8> stopped(m.faces.size(), 0);  // faces no quads, where a walk ended (points put in their side)
    std::vector<ModelFace> added;
    const auto cut_across = [&](u32 from_side, u32 to_side) {
        u32 x = from_side, y = to_side;
        for (usize guard = 0; guard <= m.faces.size(); ++guard) {
            const auto it = edges.find(directed(x, y));
            const auto back = edges.find(directed(y, x));
            // The face on this side of the edge: the one that has x -> y, else y -> x.
            const bool forward = it != edges.end() && done[it->second.face] == 0;
            const auto found = forward ? it : back;
            if (found == edges.end()) return;
            if (done[found->second.face] != 0) {
                // Reached again from the other way: a face that is no quad still takes the points on this side too
                // (else the quad before it has them and it has not: a crack).
                for (const auto& side : {it, back}) {
                    if (side == edges.end() || stopped[side->second.face] == 0) continue;
                    auto& c = m.faces[side->second.face].corners;
                    for (usize i = 0; i < c.size(); ++i) {
                        const u32 a = c[i], b = c[(i + 1) % c.size()];
                        if (!((a == x && b == y) || (a == y && b == x))) continue;
                        const std::vector<u32> between = points_on(a, b);
                        c.insert(c.begin() + static_cast<std::ptrdiff_t>(i + 1), between.begin(), between.end());
                        break;
                    }
                }
                return;
            }
            const u32 f = found->second.face;
            auto& c = m.faces[f].corners;
            const usize k = c.size();
            const u32 i = found->second.corner;
            done[f] = 1;
            if (k != 4) {
                stopped[f] = 1;
                // Not a quad: the cut stops here; the points go into its side so it stays joined.
                const u32 a = c[i], b = c[(i + 1) % k];
                const std::vector<u32> between = points_on(a, b);
                c.insert(c.begin() + static_cast<std::ptrdiff_t>(i + 1), between.begin(), between.end());
                return;
            }
            // The quad a b z w (a -> b the edge we came by, as the face has it). Fractions count from x's side:
            // x is a (the face has x -> y) or b (it has y -> x); the far edge's point beside x is w or z.
            const u32 a = c[i], z = c[(i + 2) % 4], w = c[(i + 3) % 4];
            const bool from_a = a == x;
            const u32 far_x = from_a ? w : z, far_y = from_a ? z : w;
            const std::vector<u32> on_near = points_on(x, y), on_far = points_on(far_x, far_y);
            std::vector<u32> near{x}, far{far_x};
            near.insert(near.end(), on_near.begin(), on_near.end());
            far.insert(far.end(), on_far.begin(), on_far.end());
            near.push_back(y);
            far.push_back(far_y);
            const u8 colour = m.faces[f].colour;
            for (usize s = 0; s + 1 < near.size(); ++s) {
                ModelFace q;
                q.corners = from_a ? std::vector<u32>{near[s], near[s + 1], far[s + 1], far[s]} : std::vector<u32>{near[s + 1], near[s], far[s], far[s + 1]};
                q.colour = colour;
                if (s == 0) m.faces[f] = q;
                else added.push_back(std::move(q));
            }
            x = far_x;
            y = far_y;
        }
    };
    cut_across(edge[0], edge[1]);
    // The other way: the face on the other side of the first edge (it has edge[1] -> edge[0]).
    cut_across(edge[1], edge[0]);
    m.faces.insert(m.faces.end(), added.begin(), added.end());
    return finish(m, before);
}

std::string cut_face(Model& m, u32 face, u32 a, u32 b) {
    if (face >= m.faces.size()) return "there is no face " + std::to_string(face);
    const auto& c = m.faces[face].corners;
    const auto ia = std::find(c.begin(), c.end(), a), ib = std::find(c.begin(), c.end(), b);
    if (ia == c.end() || ib == c.end()) return "both points must be corners of the face";
    const usize k = c.size();
    const usize i = static_cast<usize>(ia - c.begin()), j = static_cast<usize>(ib - c.begin());
    if (i == j || (i + 1) % k == j || (j + 1) % k == i) return "the corners must not be neighbours";
    const Model before = m;
    ModelFace one{{}, m.faces[face].colour}, two{{}, m.faces[face].colour};
    for (usize s = i;; s = (s + 1) % k) {
        one.corners.push_back(c[s]);
        if (s == j) break;
    }
    for (usize s = j;; s = (s + 1) % k) {
        two.corners.push_back(c[s]);
        if (s == i) break;
    }
    m.faces[face] = std::move(one);
    m.faces.push_back(std::move(two));
    return finish(m, before);
}

std::string knife_face(Model& m, u32 face, const ModelEdge& edge_a, float at_a, const ModelEdge& edge_b, float at_b) {
    if (face >= m.faces.size()) return "there is no face " + std::to_string(face);
    const Model before = m;
    const auto edges = directed_edges(m);
    // A point on an edge: a corner when it is at an end, else a new one put into the faces on both sides.
    const auto point_on = [&](const ModelEdge& e, float at, std::string& why) -> u32 {
        if (e[0] >= m.points.size() || e[1] >= m.points.size() || e[0] == e[1]) {
            why = "no edge " + std::to_string(e[0]) + " to " + std::to_string(e[1]);
            return 0;
        }
        if (!std::isfinite(at) || at < 0.0f || at > 1.0f) {
            why = "at must be 0 to 1";
            return 0;
        }
        if (at < 1e-4f) return e[0];
        if (at > 1.0f - 1e-4f) return e[1];
        const u32 p = static_cast<u32>(m.points.size());
        m.points.push_back(m.points[e[0]] + (m.points[e[1]] - m.points[e[0]]) * at);
        bool any = false;
        for (const bool forward : {true, false}) {
            const u32 from = forward ? e[0] : e[1], to = forward ? e[1] : e[0];
            const auto it = edges.find(directed(from, to));
            if (it == edges.end()) continue;
            auto& c = m.faces[it->second.face].corners;
            const auto at_from = std::find(c.begin(), c.end(), from);
            const usize i = static_cast<usize>(at_from - c.begin());
            if (at_from == c.end() || c[(i + 1) % c.size()] != to) continue;
            c.insert(c.begin() + static_cast<std::ptrdiff_t>(i + 1), p);
            any = true;
        }
        if (!any) why = "points " + std::to_string(e[0]) + " and " + std::to_string(e[1]) + " are no edge";
        return p;
    };
    std::string why;
    const u32 p = point_on(edge_a, at_a, why);
    const u32 q = why.empty() ? point_on(edge_b, at_b, why) : 0;
    if (!why.empty()) {
        m = before;
        return why;
    }
    if (std::string bad = cut_face(m, face, p, q); !bad.empty()) {
        m = before;
        return bad;
    }
    return {};
}

std::string delete_faces(Model& m, std::span<const u32> faces_in) {
    if (std::string bad = check_faces(m, faces_in); !bad.empty()) return bad;
    const Model before = m;
    std::vector<u8> gone(m.faces.size(), 0);
    for (const u32 f : faces_in) gone[f] = 1;
    std::vector<ModelFace> kept;
    for (usize f = 0; f < m.faces.size(); ++f) {
        if (gone[f] == 0) kept.push_back(std::move(m.faces[f]));
    }
    m.faces = std::move(kept);
    return finish(m, before);
}

std::string flip_faces(Model& m, std::span<const u32> faces_in) {
    if (std::string bad = check_faces(m, faces_in); !bad.empty()) return bad;
    for (const u32 f : unique(faces_in)) std::reverse(m.faces[f].corners.begin(), m.faces[f].corners.end());
    return {};
}

std::string weld_points(Model& m, std::span<const u32> points_in) {
    if (std::string bad = check_points(m, points_in); !bad.empty()) return bad;
    const std::vector<u32> points = unique(points_in);
    if (points.size() < 2) return "name two points or more";
    const Model before = m;
    Vec3 middle{};
    for (const u32 p : points) middle = middle + m.points[p];
    middle = middle * (1.0f / static_cast<float>(points.size()));
    const u32 keep = points.front();
    m.points[keep] = middle;
    std::vector<u8> merged(m.points.size(), 0);
    for (const u32 p : points) merged[p] = 1;
    for (ModelFace& f : m.faces) {
        for (u32& c : f.corners) {
            if (merged[c] != 0) c = keep;
        }
    }
    return finish(m, before);
}

std::string weld_close(Model& m, float distance, std::span<const u32> points) {
    if (!std::isfinite(distance) || distance < 0.0f) return "distance must be 0 metres or more";
    if (!points.empty()) {
        if (std::string bad = check_points(m, points); !bad.empty()) return bad;
    }
    const Model before = m;
    std::vector<u32> which = points.empty() ? std::vector<u32>(m.points.size()) : unique(points);
    if (points.empty()) std::iota(which.begin(), which.end(), 0u);
    // A grid of cells `distance` wide: only neighbours are compared.
    const float cell = std::max(distance, 1e-5f);
    std::unordered_map<u64, std::vector<u32>> grid;
    const auto key = [&](i64 x, i64 y, i64 z) { return mix(mix(mix(0, static_cast<u64>(x)), static_cast<u64>(y)), static_cast<u64>(z)); };
    std::vector<u32> to(m.points.size());
    std::iota(to.begin(), to.end(), 0u);
    for (const u32 p : which) {
        const Vec3 at = m.points[p];
        const i64 cx = static_cast<i64>(std::floor(at.x / cell)), cy = static_cast<i64>(std::floor(at.y / cell)), cz = static_cast<i64>(std::floor(at.z / cell));
        bool found = false;
        for (i64 dx = -1; dx <= 1 && !found; ++dx) {
            for (i64 dy = -1; dy <= 1 && !found; ++dy) {
                for (i64 dz = -1; dz <= 1 && !found; ++dz) {
                    const auto it = grid.find(key(cx + dx, cy + dy, cz + dz));
                    if (it == grid.end()) continue;
                    for (const u32 q : it->second) {
                        if (length(m.points[q] - at) <= distance) {
                            to[p] = q;
                            found = true;
                            break;
                        }
                    }
                }
            }
        }
        if (!found) grid[key(cx, cy, cz)].push_back(p);
    }
    for (ModelFace& f : m.faces) {
        for (u32& c : f.corners) c = to[c];
    }
    return finish(m, before);
}

std::string bridge_faces(Model& m, u32 fa, u32 fb) {
    if (fa >= m.faces.size() || fb >= m.faces.size() || fa == fb) return "name two faces";
    const std::vector<u32> a = m.faces[fa].corners, b = m.faces[fb].corners;
    if (a.size() != b.size()) return "the faces must have as many corners (" + std::to_string(a.size()) + " and " + std::to_string(b.size()) + ")";
    const usize k = a.size();
    // b runs the other way round (it faces the other way): a_i pairs with b_(s - i); the shift nearest all round.
    usize best = 0;
    float best_d = 1e30f;
    for (usize s = 0; s < k; ++s) {
        float d = 0.0f;
        for (usize i = 0; i < k; ++i) d += length(m.points[a[i]] - m.points[b[(s + k - i) % k]]);
        if (d < best_d) {
            best_d = d;
            best = s;
        }
    }
    const Model before = m;
    const u8 colour = m.faces[fa].colour;
    std::vector<ModelFace> tube;
    for (usize i = 0; i < k; ++i) {
        const u32 ai = a[i], an = a[(i + 1) % k];
        const u32 bi = b[(best + k - i) % k], bn = b[(best + 2 * k - i - 1) % k];
        tube.push_back({{ai, an, bn, bi}, colour});
    }
    std::vector<ModelFace> kept;
    for (usize f = 0; f < m.faces.size(); ++f) {
        if (f != fa && f != fb) kept.push_back(std::move(m.faces[f]));
    }
    kept.insert(kept.end(), tube.begin(), tube.end());
    m.faces = std::move(kept);
    return finish(m, before);
}

std::string duplicate_faces(Model& m, std::span<const u32> faces_in, const Vec3& offset, std::vector<u32>* faces_out) {
    if (std::string bad = check_faces(m, faces_in); !bad.empty()) return bad;
    const Model before = m;
    std::unordered_map<u32, u32> copy;
    std::vector<u32> made;
    for (const u32 f : unique(faces_in)) {
        ModelFace dup = m.faces[f];
        for (u32& p : dup.corners) {
            const auto [it, fresh] = copy.emplace(p, static_cast<u32>(m.points.size()));
            if (fresh) m.points.push_back(m.points[p] + offset);
            p = it->second;
        }
        made.push_back(static_cast<u32>(m.faces.size()));
        m.faces.push_back(std::move(dup));
    }
    if (std::string bad = finish(m, before); !bad.empty()) return bad;
    if (faces_out != nullptr) *faces_out = made;
    return {};
}

std::string mirror_model(Model& m, usize axis) {
    if (axis > 2) return "axis must be x, y or z";
    const Model before = m;
    const u32 count = static_cast<u32>(m.points.size());
    const usize faces = m.faces.size();
    for (u32 p = 0; p < count; ++p) {
        Vec3 q = m.points[p];
        (axis == 0 ? q.x : axis == 1 ? q.y : q.z) *= -1.0f;
        m.points.push_back(q);
    }
    for (usize f = 0; f < faces; ++f) {
        ModelFace copy = m.faces[f];
        for (u32& c : copy.corners) c += count;
        std::reverse(copy.corners.begin(), copy.corners.end());
        m.faces.push_back(std::move(copy));
    }
    // What lay on the plane joined to its mirror, and faces that met their own mirror there (back to back) go.
    std::vector<u32> on_plane;
    for (u32 p = 0; p < m.points.size(); ++p) {
        const Vec3 q = m.points[p];
        if (std::fabs(axis == 0 ? q.x : axis == 1 ? q.y : q.z) < 1e-4f) on_plane.push_back(p);
    }
    if (!on_plane.empty()) {
        if (std::string bad = weld_close(m, 1e-4f, on_plane); !bad.empty()) {
            m = before;
            return bad;
        }
    }
    std::map<std::vector<u32>, std::vector<usize>> by_corners;
    for (usize f = 0; f < m.faces.size(); ++f) {
        std::vector<u32> key = m.faces[f].corners;
        std::sort(key.begin(), key.end());
        by_corners[key].push_back(f);
    }
    std::vector<u8> gone(m.faces.size(), 0);
    const auto on_plane_point = [&](u32 p) {
        const Vec3 q = m.points[p];
        return std::fabs(axis == 0 ? q.x : axis == 1 ? q.y : q.z) < 1e-4f;
    };
    for (const auto& [key, list] : by_corners) {
        // (Only faces lying on the mirror's plane met their own mirror there.)
        if (list.size() >= 2 && std::all_of(key.begin(), key.end(), on_plane_point)) {
            for (const usize f : list) gone[f] = 1;
        }
    }
    std::vector<ModelFace> kept;
    for (usize f = 0; f < m.faces.size(); ++f) {
        if (gone[f] == 0) kept.push_back(std::move(m.faces[f]));
    }
    m.faces = std::move(kept);
    return finish(m, before);
}

std::string colour_faces(Model& m, std::span<const u32> faces_in, const Vec3& colour) {
    if (std::string bad = check_faces(m, faces_in); !bad.empty()) return bad;
    for (const float v : {colour.x, colour.y, colour.z}) {
        if (!std::isfinite(v) || v < 0.0f || v > 1.0f) return "a colour is 0 to 1";
    }
    const Model before = m;
    // (The faces let go of their colours first, so a colour only they had makes room.)
    std::string why;
    const u8 c = colour_index(m, colour, why);
    if (!why.empty()) {
        // Full: free the faces' own colours and try again.
        Model freed = m;
        for (const u32 f : faces_in) freed.faces[f].colour = 0;
        drop_unused_colours(freed);
        why.clear();
        const u8 again = colour_index(freed, colour, why);
        if (!why.empty()) {
            m = before;
            return why;
        }
        m = std::move(freed);
        for (const u32 f : faces_in) m.faces[f].colour = again;
        return finish(m, before);
    }
    for (const u32 f : faces_in) m.faces[f].colour = c;
    return finish(m, before);
}

void colour_all(Model& m, const Vec3& colour) {
    m.colours = {colour};
    for (ModelFace& f : m.faces) f.colour = 0;
}

std::optional<ModelHit> pick_face(const Model& m, const Vec3& from, const Vec3& dir) {
    std::optional<ModelHit> best;
    for (u32 fi = 0; fi < m.faces.size(); ++fi) {
        const ModelFace& f = m.faces[fi];
        const Vec3 n = normalize_or_zero(face_normal(m, f));
        const float facing = dot(n, dir);
        if (std::fabs(facing) < 1e-8f) continue;
        const float t = dot(m.points[f.corners[0]] - from, n) / facing;
        if (t < 0.0f || (best && t >= best->distance)) continue;
        const Vec3 hit = from + dir * t;
        // Inside: on the inner side of every edge (any face, convex or not: crossing count in its plane).
        const Flat flat = flatten(m, f, n);
        const Vec3 a = std::fabs(n.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
        const Vec3 u = normalize_or_zero(cross(a, n));
        const Vec3 v = cross(n, u);
        const float hx = dot(hit, u), hy = dot(hit, v);
        bool in = false;
        const usize k = flat.x.size();
        for (usize i = 0, j = k - 1; i < k; j = i++) {
            if ((flat.y[i] > hy) != (flat.y[j] > hy) &&
                hx < (flat.x[j] - flat.x[i]) * (hy - flat.y[i]) / (flat.y[j] - flat.y[i]) + flat.x[i]) {
                in = !in;
            }
        }
        if (in) best = ModelHit{fi, t, hit};
    }
    return best;
}

} // namespace giant::editor
