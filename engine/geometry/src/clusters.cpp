#include "giant/geometry/clusters.h"

#include "giant/core/assert.h"

#include <clusterlod.h>
#include <meshoptimizer.h>

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giant::geometry {

namespace {

static_assert(k_terminal_error == std::numeric_limits<float>::max());

LodBounds to_bounds(const clodBounds& b) {
    return {{b.center[0], b.center[1], b.center[2]}, b.radius, b.error};
}

float max_abs_scale(const Vec3& s) {
    return std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)});
}

Vec3 to_view(const LodView& view, const Vec3& p) {
    return view.position +
           rotate(view.rotation, Vec3{p.x * view.scale.x, p.y * view.scale.y, p.z * view.scale.z});
}

} // namespace

namespace {

// Per vertex, keys of its morph deltas (0: no target moves it): `all`
// over its position and normal moves, which merging must match, and
// `moves` over its position moves alone, which tell a seam (corners at
// one place a morph pulls apart; a hard edge whose normals turn apart is
// not one).
struct MorphKeys {
    std::vector<u64> all;
    std::vector<u64> moves;
};
MorphKeys morph_keys(usize vertex_count, std::span<const MorphTarget> morphs) {
    MorphKeys keys{std::vector<u64>(vertex_count, 0), std::vector<u64>(vertex_count, 0)};
    const auto mix = [](u64& h, u64 v) { h = (h ^ v) * 0x100000001b3ull + 0x9e3779b97f4a7c15ull; };
    const auto bits = [](float f) {
        u32 b = 0;
        std::memcpy(&b, &f, sizeof(b));
        return f == 0.0f ? 0u : b; // -0 and +0 alike
    };
    for (usize t = 0; t < morphs.size(); ++t) {
        u32 last = 0;
        for (usize d = 0; d < morphs[t].deltas.size(); ++d) {
            const MorphDelta& delta = morphs[t].deltas[d];
            GIANT_ASSERT(delta.vertex < vertex_count, "morph delta vertex out of range");
            GIANT_ASSERT(d == 0 || delta.vertex > last, "morph deltas in increasing vertex order");
            last = delta.vertex;
            u64& h = keys.all[delta.vertex];
            u64& g = keys.moves[delta.vertex];
            const bool moves = !(delta.position == Vec3{});
            mix(h, t + 1);
            if (moves) mix(g, t + 1);
            for (const float f : {delta.position.x, delta.position.y, delta.position.z}) {
                mix(h, bits(f));
                if (moves) mix(g, bits(f));
            }
            for (const float f : {delta.normal.x, delta.normal.y, delta.normal.z}) mix(h, bits(f));
            if (h == 0) h = 1; // (0 stays "unmoved")
            if (moves && g == 0) g = 1;
        }
    }
    return keys;
}

// Whether every output vertex's sources had the same deltas (keys are
// hashes: a collision would merge vertices that move apart).
bool merged_alike(std::span<const MorphTarget> morphs, std::span<const u32> remap, usize unique) {
    std::vector<u32> sources(unique, 0);
    for (const u32 r : remap) {
        if (r != ~0u) ++sources[r];
    }
    std::vector<u32> seen(unique, 0);
    std::vector<const MorphDelta*> first(unique, nullptr);
    bool alike = true;
    for (const MorphTarget& t : morphs) {
        // (Only the entries a target touches are checked and reset.)
        for (const MorphDelta& d : t.deltas) {
            const u32 r = remap[d.vertex];
            if (r == ~0u) continue;
            ++seen[r];
            if (first[r] == nullptr) {
                first[r] = &d;
            } else if (!(first[r]->position == d.position) || !(first[r]->normal == d.normal)) {
                alike = false;
            }
        }
        for (const MorphDelta& d : t.deltas) {
            const u32 r = remap[d.vertex];
            if (r == ~0u || seen[r] == 0) continue;
            if (seen[r] != sources[r]) alike = false;
            seen[r] = 0;
            first[r] = nullptr;
        }
        if (!alike) return false;
    }
    return true;
}

// build_clusters, and with `weights` (one per source vertex) the skinned
// form: vertices told apart by their weights, morph keys and `colors` (empty, or one word each) too
// (`out_weights` gets one per output vertex, `out_morphs` the targets
// renumbered), and without `levels` the original triangles alone.
ClusterMesh build(const TriangleMesh& source, std::span<const u8> locked, const SkinWeights* weights,
                  std::vector<SkinWeights>* out_weights, std::span<const MorphTarget> morphs,
                  std::vector<MorphTarget>* out_morphs, bool levels, std::span<const u32> colors = {},
                  std::vector<u32>* out_colors = nullptr) {
    ClusterMesh out;
    if (source.indices.size() < 3 || source.vertices.empty()) {
        return out;
    }
    const usize index_count = source.indices.size() - source.indices.size() % 3;
    for (usize i = 0; i < index_count; ++i) {
        GIANT_ASSERT(source.indices[i] < source.vertices.size(), "triangle index out of range");
    }
    out.source_triangles = static_cast<u32>(index_count / 3);

    // Merge duplicate vertices (exporters write many), so clusters and the
    // simplifier see the real connectivity.
    std::vector<u32> remap(source.vertices.size());
    usize unique = 0;
    MorphKeys keys; // per source vertex, then per output vertex
    if (!morphs.empty()) keys = morph_keys(source.vertices.size(), morphs);
    if (weights == nullptr) {
        unique = meshopt_generateVertexRemap(remap.data(), source.indices.data(), index_count, source.vertices.data(),
                                             source.vertices.size(), sizeof(Vertex));
    } else {
        static_assert(sizeof(SkinWeights) == 12);
        meshopt_Stream streams[4] = {{source.vertices.data(), sizeof(Vertex), sizeof(Vertex)},
                                     {weights, sizeof(SkinWeights), sizeof(SkinWeights)}};
        usize stream_count = 2;
        if (!colors.empty()) streams[stream_count++] = {colors.data(), sizeof(u32), sizeof(u32)};
        if (!morphs.empty()) streams[stream_count++] = {keys.all.data(), sizeof(u64), sizeof(u64)};
        unique = meshopt_generateVertexRemapMulti(remap.data(), source.indices.data(), index_count,
                                                  source.vertices.size(), streams, stream_count);
        if (!morphs.empty() && !merged_alike(morphs, remap, unique)) {
            // (A hash collision: vanishingly rare.) Moved vertices kept
            // apart, each its own key.
            for (usize v = 0; v < keys.all.size(); ++v) {
                if (keys.all[v] != 0) keys.all[v] = v + 1;
            }
            unique = meshopt_generateVertexRemapMulti(remap.data(), source.indices.data(), index_count,
                                                      source.vertices.size(), streams, stream_count);
        }
        out_weights->resize(unique);
        meshopt_remapVertexBuffer(out_weights->data(), weights, source.vertices.size(), sizeof(SkinWeights),
                                  remap.data());
        if (!colors.empty()) {
            out_colors->resize(unique);
            meshopt_remapVertexBuffer(out_colors->data(), colors.data(), source.vertices.size(), sizeof(u32), remap.data());
        }
        // Each target's deltas on the output vertices (merged vertices had
        // the same deltas: their keys matched); unused vertices dropped.
        out_morphs->resize(morphs.size());
        for (usize t = 0; t < morphs.size(); ++t) {
            MorphTarget& to = (*out_morphs)[t];
            to.name = morphs[t].name;
            to.weight = morphs[t].weight;
            to.deltas.clear();
            for (const MorphDelta& d : morphs[t].deltas) {
                if (remap[d.vertex] == ~0u) continue;
                to.deltas.push_back({remap[d.vertex], d.position, d.normal});
            }
            std::sort(to.deltas.begin(), to.deltas.end(),
                      [](const MorphDelta& a, const MorphDelta& b) { return a.vertex < b.vertex; });
            to.deltas.erase(std::unique(to.deltas.begin(), to.deltas.end(),
                                        [](const MorphDelta& a, const MorphDelta& b) { return a.vertex == b.vertex; }),
                            to.deltas.end());
        }
        if (!morphs.empty()) {
            std::vector<u64> merged(unique);
            meshopt_remapVertexBuffer(merged.data(), keys.moves.data(), source.vertices.size(), sizeof(u64),
                                      remap.data());
            keys.moves = std::move(merged);
            keys.all.clear();
        }
    }
    out.vertices.resize(unique);
    meshopt_remapVertexBuffer(out.vertices.data(), source.vertices.data(), source.vertices.size(),
                              sizeof(Vertex), remap.data());
    std::vector<u32> indices(index_count);
    meshopt_remapIndexBuffer(indices.data(), source.indices.data(), index_count, remap.data());

    GIANT_ASSERT(locked.empty() || locked.size() == source.vertices.size(), "one lock flag per vertex");
    std::vector<unsigned char> locks;
    if (!locked.empty()) {
        locks.assign(unique, 0);
        for (usize i = 0; i < locked.size(); ++i) {
            if (remap[i] == ~0u) continue;
            if (locked[i] == k_vertex_seam) {
                locks[remap[i]] |= meshopt_SimplifyVertex_Protect;
            } else if (locked[i] != 0) {
                locks[remap[i]] = meshopt_SimplifyVertex_Lock;
            }
        }
    }

    // A skinned mesh's weight and morph seams (corners at one place with
    // other weights or deltas) protected at every level: a coarse triangle
    // never takes a corner from across one, which a pose or a morph would
    // tear away.
    if (weights != nullptr && levels) {
        std::vector<u32> twin(unique);
        meshopt_generatePositionRemap(twin.data(), &out.vertices[0].position.x, unique, sizeof(Vertex));
        for (usize i = 0; i < unique; ++i) {
            const SkinWeights& a = (*out_weights)[i];
            const SkinWeights& b = (*out_weights)[twin[i]];
            if (a.joints == b.joints && a.weights == b.weights && (keys.moves.empty() || keys.moves[i] == keys.moves[twin[i]])) {
                continue;
            }
            if (locks.empty()) locks.assign(unique, 0);
            locks[i] |= meshopt_SimplifyVertex_Protect;
            locks[twin[i]] |= meshopt_SimplifyVertex_Protect;
        }
    }

    clodConfig config = clodDefaultConfig(k_cluster_max_triangles);
    config.max_vertices = k_cluster_max_vertices;
    config.optimize_bounds = true; // tight culling spheres
    // Every level indexes the one vertex array, unmoved (skinned meshes'
    // weights stay each vertex's own): nothing may move vertices.
    GIANT_ASSERT(!config.simplify_dilate_borders, "simplification must not move vertices");
    if (weights != nullptr || std::any_of(locked.begin(), locked.end(), [](u8 l) { return l != 0; })) {
        // (Sloppy simplification ignores the seams' protection, and drops triangles between locked
        // corners: a terrain tile's far levels lost whole spans of the skirt walls.)
        config.simplify_fallback_sloppy = false;
    }
    const bool base_only = weights != nullptr && !levels;
    if (base_only) {
        // Every first group counts as stuck: nothing is simplified (a ratio
        // of 1 makes the attempt cheap), so the original triangles are the
        // only level.
        config.simplify_ratio = 1.0f;
        config.simplify_threshold = 0.0f;
    }

    // Normals take part in simplification, as in meshoptimizer's own demo,
    // and uvs lightly (uv seams are kept anyway: the vertices either side
    // differ). Simplification only drops vertices, so the survivors keep
    // their uvs and tangents.
    const float attribute_weights[5] = {0.5f, 0.5f, 0.5f, 0.1f, 0.1f};
    static_assert(offsetof(Vertex, uv) == offsetof(Vertex, normal) + 12, "normal then uv, 5 floats");
    clodMesh mesh{};
    mesh.indices = indices.data();
    mesh.index_count = indices.size();
    mesh.vertex_count = out.vertices.size();
    mesh.vertex_positions = &out.vertices[0].position.x;
    mesh.vertex_positions_stride = sizeof(Vertex);
    mesh.vertex_lock = locks.empty() ? nullptr : locks.data();
    mesh.vertex_attributes = &out.vertices[0].normal.x;
    mesh.vertex_attributes_stride = sizeof(Vertex);
    mesh.attribute_weights = attribute_weights;
    mesh.attribute_count = 5;

    std::vector<clodGroup> groups;
    clodBuild(config, mesh, [&](clodGroup group, const clodCluster* clusters, usize count) -> int {
        if (base_only && group.depth > 0) {
            return -1; // (not expected: every first group is terminal) only the original triangles
        }
        if (base_only) {
            group.simplified.error = k_terminal_error;
        }
        ClusterGroup g;
        g.depth = static_cast<u32>(group.depth);
        g.first_cluster = static_cast<u32>(out.clusters.size());
        g.cluster_count = static_cast<u32>(count);
        g.simplified = to_bounds(group.simplified);
        const u32 group_index = static_cast<u32>(out.groups.size());
        for (usize i = 0; i < count; ++i) {
            const clodCluster& c = clusters[i];
            Cluster cluster;
            cluster.first_index = static_cast<u32>(out.indices.size());
            cluster.triangle_count = static_cast<u32>(c.index_count / 3);
            cluster.vertex_count = static_cast<u32>(c.vertex_count);
            cluster.group = group_index;
            cluster.refined = c.refined;
            cluster.bounds = {{c.bounds.center[0], c.bounds.center[1], c.bounds.center[2]},
                              c.bounds.radius};
            out.indices.insert(out.indices.end(), c.indices, c.indices + c.index_count);
            out.clusters.push_back(cluster);
        }
        out.groups.push_back(g);
        groups.push_back(group);
        return static_cast<int>(group_index);
    });
    if (out.groups.empty()) {
        out.clusters.clear();
        out.indices.clear();
        return out;
    }

    out.levels = out.groups.back().depth + 1;
    const usize node_width = 8;
    std::vector<clodNode> nodes(clodBuildHierarchyBound(groups.size(), node_width, out.levels));
    nodes.resize(
        clodBuildHierarchy(nodes.data(), groups.data(), groups.size(), node_width, out.levels));
    out.nodes.reserve(nodes.size());
    for (const clodNode& n : nodes) {
        out.nodes.push_back({to_bounds(n.bounds), n.group, n.child_offset, n.child_count});
    }

    const meshopt_Bounds all = meshopt_computeSphereBounds(
        &out.vertices[0].position.x, out.vertices.size(), sizeof(Vertex), nullptr, 0);
    out.bounds = {{all.center[0], all.center[1], all.center[2]}, all.radius};
    return out;
}

} // namespace

ClusterMesh merge_clusters(std::vector<ClusterMesh> parts) {
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const ClusterMesh& m) { return m.empty(); }), parts.end());
    if (parts.empty()) return {};
    if (parts.size() == 1) return std::move(parts.front());
    ClusterMesh out;
    usize vertices = 0, indices = 0, clusters = 0, group_count = 0;
    bool grows = true;
    for (const ClusterMesh& p : parts) {
        vertices += p.vertices.size();
        indices += p.indices.size();
        clusters += p.clusters.size();
        group_count += p.groups.size();
        grows = grows && p.grow.size() == p.vertices.size();
    }
    out.vertices.reserve(vertices);
    out.indices.reserve(indices);
    if (grows) out.grow.reserve(vertices);
    // Every part's groups and clusters with their numbers moved on past the parts before.
    std::vector<ClusterGroup> groups;
    std::vector<Cluster> all;
    groups.reserve(group_count);
    all.reserve(clusters);
    for (ClusterMesh& p : parts) {
        const u32 v0 = static_cast<u32>(out.vertices.size());
        const u32 i0 = static_cast<u32>(out.indices.size());
        const u32 c0 = static_cast<u32>(all.size());
        const u32 g0 = static_cast<u32>(groups.size());
        out.vertices.insert(out.vertices.end(), p.vertices.begin(), p.vertices.end());
        if (grows) out.grow.insert(out.grow.end(), p.grow.begin(), p.grow.end());
        for (const u32 i : p.indices) out.indices.push_back(i + v0);
        for (Cluster c : p.clusters) {
            c.first_index += i0;
            c.group += g0;
            if (c.refined >= 0) c.refined += static_cast<i32>(g0);
            all.push_back(c);
        }
        for (ClusterGroup g : p.groups) {
            g.first_cluster += c0;
            groups.push_back(g);
        }
        out.source_triangles += p.source_triangles;
        p = {}; // (a part's memory goes as soon as it is taken)
    }
    // Groups in increasing depth (each part's were), their clusters following them.
    std::vector<u32> order(groups.size());
    for (u32 i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return groups[a].depth < groups[b].depth; });
    std::vector<u32> moved(groups.size());
    for (u32 i = 0; i < order.size(); ++i) moved[order[i]] = i;
    out.groups.reserve(groups.size());
    out.clusters.reserve(all.size());
    std::vector<clodGroup> for_tree;
    for_tree.reserve(groups.size());
    for (const u32 old : order) {
        ClusterGroup g = groups[old];
        const u32 first = static_cast<u32>(out.clusters.size());
        for (u32 c = 0; c < g.cluster_count; ++c) {
            Cluster cluster = all[g.first_cluster + c];
            cluster.group = moved[cluster.group];
            if (cluster.refined >= 0) cluster.refined = static_cast<i32>(moved[static_cast<u32>(cluster.refined)]);
            out.clusters.push_back(cluster);
        }
        g.first_cluster = first;
        out.groups.push_back(g);
        clodGroup tree{};
        tree.depth = static_cast<int>(g.depth);
        tree.simplified.center[0] = g.simplified.center.x;
        tree.simplified.center[1] = g.simplified.center.y;
        tree.simplified.center[2] = g.simplified.center.z;
        tree.simplified.radius = g.simplified.radius;
        tree.simplified.error = g.simplified.error;
        for_tree.push_back(tree);
    }
    out.levels = out.groups.back().depth + 1;
    const usize node_width = 8;
    std::vector<clodNode> nodes(clodBuildHierarchyBound(for_tree.size(), node_width, out.levels));
    nodes.resize(clodBuildHierarchy(nodes.data(), for_tree.data(), for_tree.size(), node_width, out.levels));
    out.nodes.reserve(nodes.size());
    for (const clodNode& n : nodes) out.nodes.push_back({to_bounds(n.bounds), n.group, n.child_offset, n.child_count});
    const meshopt_Bounds whole =
        meshopt_computeSphereBounds(&out.vertices[0].position.x, out.vertices.size(), sizeof(Vertex), nullptr, 0);
    out.bounds = {{whole.center[0], whole.center[1], whole.center[2]}, whole.radius};
    return out;
}

ClusterMesh build_clusters(const TriangleMesh& source, std::span<const u8> locked, const Growing& growing) {
    ClusterMesh out = build(source, locked, nullptr, nullptr, {}, nullptr, true);
    if (growing.on) out.grow = grow_directions(out.vertices, growing.with);
    return out;
}

namespace {

// The relief words (mesh.h's k_relief_*) of a skinned mesh's vertices: by
// place (bit for bit), a place whose vertices differ in their normal,
// weights or morphs is fixed and flat, one whose vertices differ in their
// uvs alone fixed; and so is every place on an edge of the original
// triangles (depth 0) that is not shared by exactly two of them (the open
// border, or more than two faces).
// Places match bit for bit: two vertices a hair apart (a seam the exporter
// welded inexactly) are two places, each on an open border, so both are
// pinned fixed and flat. That is safe (no crack: neither moves; the seam is
// only not rounded or displaced), and costs nothing where seams are exact.
std::vector<u32> relief_words(const ClusterMesh& mesh, std::span<const SkinWeights> weights,
                              std::span<const MorphTarget> morphs) {
    const usize n = mesh.vertices.size();
    std::vector<u32> place(n);
    meshopt_generatePositionRemap(place.data(), &mesh.vertices[0].position.x, n, sizeof(Vertex));
    const std::vector<u64> moved = morphs.empty() ? std::vector<u64>(n, 0) : morph_keys(n, morphs).all;
    std::vector<u32> pins(n, 0); // by place: its first vertex
    for (usize i = 0; i < n; ++i) {
        const usize r = place[i];
        const Vertex& a = mesh.vertices[i];
        const Vertex& b = mesh.vertices[r];
        const bool same_shape = pack_octahedral(a.normal) == pack_octahedral(b.normal) && weights[i] == weights[r] &&
                                moved[i] == moved[r];
        if (!same_shape) {
            pins[r] |= k_relief_fixed | k_relief_flat;
        } else if (!(a.uv == b.uv)) {
            pins[r] |= k_relief_fixed;
        }
    }
    std::vector<u64> edges;
    for (const Cluster& c : mesh.clusters) {
        if (mesh.groups[c.group].depth != 0) continue;
        for (u32 t = 0; t < c.triangle_count; ++t) {
            const u32* tri = &mesh.indices[c.first_index + t * 3];
            for (u32 e = 0; e < 3; ++e) {
                const u64 p = place[tri[e]];
                const u64 q = place[tri[(e + 1) % 3]];
                if (p != q) edges.push_back(std::min(p, q) << 32 | std::max(p, q));
            }
        }
    }
    std::sort(edges.begin(), edges.end());
    for (usize i = 0; i < edges.size();) {
        usize j = i;
        while (j < edges.size() && edges[j] == edges[i]) ++j;
        if (j - i != 2) {
            pins[edges[i] >> 32] |= k_relief_fixed | k_relief_flat;
            pins[edges[i] & 0xFFFF'FFFFu] |= k_relief_fixed | k_relief_flat;
        }
        i = j;
    }
    std::vector<u32> words(n);
    for (usize i = 0; i < n; ++i) words[i] = k_relief_vertex | pins[place[i]];
    return words;
}

} // namespace

void paint_vertices(ClusterMesh& mesh, std::span<const Vertex> vertices, std::span<const u32> colors) {
    if (colors.size() != vertices.size()) return;
    // (Told apart by all they are, as the builder does: it copies them whole and moves none.)
    const auto bytes = [](const Vertex& v) { return std::string_view(reinterpret_cast<const char*>(&v), sizeof(Vertex)); };
    std::unordered_map<std::string_view, u32> words;
    words.reserve(vertices.size());
    for (usize v = 0; v < vertices.size(); ++v) words.try_emplace(bytes(vertices[v]), pack_paint(colors[v]));
    mesh.grow.assign(mesh.vertices.size(), 0);
    for (usize v = 0; v < mesh.vertices.size(); ++v) {
        if (const auto found = words.find(bytes(mesh.vertices[v])); found != words.end()) mesh.grow[v] = found->second;
    }
    mesh.paint = k_paint_in_words;
}

SkinnedClusterMesh build_skinned_clusters(const SkinnedTriangleMesh& source, bool levels, std::span<const u8> locked) {
    SkinnedClusterMesh out;
    if (source.weights.size() != source.mesh.vertices.size()) {
        return out; // one weight per vertex, or nothing
    }
    // (Told apart by what is kept of them: two shades that pack alike do not part a vertex.)
    std::vector<u32> paint;
    if (source.colors.size() == source.mesh.vertices.size()) {
        paint.resize(source.colors.size());
        for (usize v = 0; v < paint.size(); ++v) paint[v] = pack_paint(source.colors[v]);
    }
    std::vector<u32> colors;
    out.mesh = build(source.mesh, locked, source.weights.data(), &out.weights, source.morphs, &out.morphs, levels,
                     paint, &colors);
    if (out.mesh.empty()) {
        out.weights.clear();
        out.morphs.clear();
    } else {
        out.mesh.grow = relief_words(out.mesh, out.weights, out.morphs);
        for (usize i = 0; i < colors.size(); ++i) out.mesh.grow[i] |= colors[i];
    }
    return out;
}

Frustum frustum_from_view_projection(const Mat4& m) {
    // Gribb and Hartmann: clip-space -w <= x, y <= w and z <= w (reverse-Z
    // near; the far plane is at infinity), as rows of the matrix.
    const auto row = [&m](int r) { return Vec4{m.at(r, 0), m.at(r, 1), m.at(r, 2), m.at(r, 3)}; };
    const Vec4 r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
    const auto add = [](const Vec4& a, const Vec4& b) { return Vec4{a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; };
    const auto sub = [](const Vec4& a, const Vec4& b) { return Vec4{a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; };
    Frustum f;
    f.planes = {add(r3, r0), sub(r3, r0), add(r3, r1), sub(r3, r1), sub(r3, r2)};
    for (Vec4& p : f.planes) {
        const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
        if (len > 0.0f) {
            p = {p.x / len, p.y / len, p.z / len, p.w / len};
        }
    }
    return f;
}

bool sphere_in_frustum(const Frustum& frustum, const Vec3& c, float radius) {
    for (const Vec4& p : frustum.planes) {
        if (p.x * c.x + p.y * c.y + p.z * c.z + p.w < -radius) {
            return false;
        }
    }
    return true;
}

float projected_error(const LodBounds& bounds, const LodView& view) {
    if (bounds.error >= k_terminal_error) {
        return std::numeric_limits<float>::infinity();
    }
    const float s = max_abs_scale(view.scale);
    const Vec3 c = to_view(view, bounds.center);
    const float d = length(c) - (bounds.radius + view.pose_reach) * s;
    // A positive floor: with 0 the camera inside a zero-error sphere gives
    // 0 / 0, and NaN would pass neither side of the cut (drawing both).
    const float near_plane = std::max(1e-6f, view.near_plane); // NaN gives the floor too
    return bounds.error * s / std::max(d, near_plane) * view.pixels_per_unit;
}

void select_clusters(const ClusterMesh& mesh, const LodView& view, std::vector<u32>& out,
                     const LodResidency* residency) {
    if (mesh.empty()) {
        return;
    }
    const float s = max_abs_scale(view.scale);
    if (view.frustum != nullptr &&
        !sphere_in_frustum(*view.frustum, to_view(view, mesh.bounds.center), (mesh.bounds.radius + view.pose_reach) * s)) {
        return;
    }
    const std::vector<u8>* resident =
        residency != nullptr && residency->resident != nullptr && residency->resident->size() >= mesh.groups.size()
            ? residency->resident
            : nullptr;
    const auto loaded = [resident](usize group) { return resident == nullptr || (*resident)[group] != 0; };
    const float threshold = view.threshold_pixels;
    // Depth-first over every per-level tree; a node precise enough for the
    // view holds nothing to draw (its groups' replacements are fine).
    std::vector<u32> stack;
    stack.reserve(64);
    for (u32 root = 0; root < mesh.levels && root < mesh.nodes.size(); ++root) {
        stack.push_back(root);
    }
    while (!stack.empty()) {
        const ClusterNode& node = mesh.nodes[stack.back()];
        stack.pop_back();
        if (projected_error(node.bounds, view) <= threshold) {
            continue;
        }
        if (node.group < 0) {
            for (u32 i = 0; i < node.child_count; ++i) {
                stack.push_back(node.child_offset + i);
            }
            continue;
        }
        const usize gi = static_cast<usize>(node.group);
        const ClusterGroup& group = mesh.groups[gi];
        if (projected_error(group.simplified, view) <= threshold) {
            continue; // the leaf's bounds are the group's, but do not rely on it
        }
        if (!loaded(gi)) {
            // Needed but not loaded: the clusters made from it draw instead.
            if (residency->wanted != nullptr) {
                residency->wanted->push_back(static_cast<u32>(gi));
            }
            continue;
        }
        if (resident != nullptr && residency->used != nullptr) {
            residency->used->push_back(static_cast<u32>(gi));
        }
        // The group's replacement is too coarse here. Draw each of its
        // clusters whose own detail is enough (or that cannot get finer, or
        // whose finer version is not loaded).
        for (u32 i = 0; i < group.cluster_count; ++i) {
            const u32 index = group.first_cluster + i;
            const Cluster& c = mesh.clusters[index];
            if (c.refined >= 0 && loaded(static_cast<usize>(c.refined)) &&
                projected_error(mesh.groups[static_cast<usize>(c.refined)].simplified, view) > threshold) {
                continue; // a finer version is drawn instead
            }
            if (view.frustum != nullptr &&
                !sphere_in_frustum(*view.frustum, to_view(view, c.bounds.center), (c.bounds.radius + view.pose_reach) * s)) {
                continue;
            }
            out.push_back(index);
        }
    }
}

namespace {


// A piece (a leaf): its triangles' indices into the vertices, and where it is.
struct Piece {
    std::vector<u32> indices;
    Vec3 center{};
    float area = 0.0f;
    float radius = 0.0f; // its vertices' furthest from `center`
    float error = 0.0f;  // how far it may lie from the original leaves it stands for
};

float piece_area(const std::vector<Vertex>& vertices, const std::vector<u32>& indices) {
    float sum = 0.0f;
    for (usize i = 0; i + 2 < indices.size(); i += 3) {
        const Vec3& a = vertices[indices[i]].position;
        sum += 0.5f * length(cross(vertices[indices[i + 1]].position - a, vertices[indices[i + 2]].position - a));
    }
    return sum;
}

// Its middle (the mean of its corners) and radius round that.
void measure(const std::vector<Vertex>& vertices, Piece& piece) {
    Vec3 sum{};
    for (const u32 i : piece.indices) sum = sum + vertices[i].position;
    piece.center = sum / static_cast<float>(piece.indices.size());
    piece.radius = 0.0f;
    for (const u32 i : piece.indices) piece.radius = std::max(piece.radius, length(vertices[i].position - piece.center));
    piece.area = piece_area(vertices, piece.indices);
}

// Orders `items` (indices into `at`) so that runs of `run` lie close together: halved along the
// longest side of their box again and again, at a multiple of `run`.
void spatial_order(std::vector<u32>& items, const std::vector<Vec3>& at, usize run) {
    struct Span {
        usize begin, end;
    };
    std::vector<Span> stack{{0, items.size()}};
    while (!stack.empty()) {
        const Span s = stack.back();
        stack.pop_back();
        if (s.end - s.begin <= run) continue;
        Vec3 lo = at[items[s.begin]], hi = lo;
        for (usize i = s.begin; i < s.end; ++i) {
            const Vec3& p = at[items[i]];
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
        const Vec3 size = hi - lo;
        const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
        const auto key = [&](u32 i) { return axis == 0 ? at[i].x : axis == 1 ? at[i].y : at[i].z; };
        // The split at a multiple of `run` nearest the middle, so every run but the last is whole.
        const usize half = (s.end - s.begin) / 2;
        const usize mid = s.begin + std::max(run, (half + run / 2) / run * run);
        std::nth_element(items.begin() + static_cast<std::ptrdiff_t>(s.begin), items.begin() + static_cast<std::ptrdiff_t>(mid),
                         items.begin() + static_cast<std::ptrdiff_t>(s.end), [&](u32 a, u32 b) {
                             const float ka = key(a), kb = key(b);
                             return ka < kb || (ka == kb && a < b);
                         });
        stack.push_back({s.begin, mid});
        stack.push_back({mid, s.end});
    }
}

// A sphere round both.
Sphere merge(const Sphere& a, const Sphere& b) {
    const Vec3 d = b.center - a.center;
    const float dist = length(d);
    if (dist + b.radius <= a.radius) return a;
    if (dist + a.radius <= b.radius) return b;
    const float radius = 0.5f * (dist + a.radius + b.radius);
    const Vec3 center = dist > 0.0f ? a.center + d * ((radius - a.radius) / dist) : a.center;
    return {center, radius};
}

Sphere sphere_of(const std::vector<Vertex>& vertices, std::span<const u32> indices) {
    Vec3 lo = vertices[indices[0]].position, hi = lo;
    for (const u32 i : indices) {
        const Vec3& p = vertices[i].position;
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    const Vec3 c = (lo + hi) * 0.5f;
    float r = 0.0f;
    for (const u32 i : indices) r = std::max(r, length(vertices[i].position - c));
    return {c, r};
}

} // namespace

ClusterMesh build_piece_clusters(const TriangleMesh& source, u32 piece_triangles) {
    ClusterMesh out;
    if (piece_triangles == 0 || piece_triangles > k_cluster_max_triangles || source.indices.size() < 3 * piece_triangles) {
        return out;
    }
    const usize per_piece = 3 * static_cast<usize>(piece_triangles);
    const usize piece_count = source.indices.size() / per_piece;
    for (usize i = 0; i < piece_count * per_piece; ++i) {
        GIANT_ASSERT(source.indices[i] < source.vertices.size(), "triangle index out of range");
    }
    // Corners alike in everything are one vertex (an assembly's far leaves come with three of their
    // own a triangle, and filled a cluster's vertices with a third of its triangles).
    const usize index_count = piece_count * per_piece;
    std::vector<u32> remap(source.vertices.size());
    out.vertices.resize(meshopt_generateVertexRemap(remap.data(), source.indices.data(), index_count, source.vertices.data(),
                                                    source.vertices.size(), sizeof(Vertex)));
    meshopt_remapVertexBuffer(out.vertices.data(), source.vertices.data(), source.vertices.size(), sizeof(Vertex), remap.data());
    std::vector<u32> indices(index_count);
    meshopt_remapIndexBuffer(indices.data(), source.indices.data(), index_count, remap.data());
    out.source_triangles = static_cast<u32>(piece_count * piece_triangles);
    std::vector<Piece> pieces(piece_count);
    for (usize p = 0; p < piece_count; ++p) {
        pieces[p].indices.assign(indices.begin() + static_cast<std::ptrdiff_t>(p * per_piece),
                                 indices.begin() + static_cast<std::ptrdiff_t>((p + 1) * per_piece));
        measure(out.vertices, pieces[p]);
    }
    const usize per_group = 4; // clusters

    // The current level: its pieces and its clusters, each of pieces made in one group (`refined`;
    // -1: the original pieces'), since Cluster::refined is one group.
    struct Made {
        std::vector<u32> pieces; // into `pieces`
        i32 refined = -1;
    };
    // `of` (indices into `from`) in clusters about as few as hold them: halved along the longest side
    // of their box, the first half as many full clusters, so nearby pieces stay together and what
    // is left over is in the last one.
    const auto pack = [&](const std::vector<Piece>& from, std::vector<u32> of, i32 refined, std::vector<Made>& into) {
        struct Item {
            u32 piece = 0;
            usize triangles = 0, corners = 0;
        };
        std::vector<Item> items;
        items.reserve(of.size());
        std::vector<u32> distinct;
        for (const u32 p : of) {
            distinct = from[p].indices;
            std::sort(distinct.begin(), distinct.end());
            items.push_back({p, distinct.size() / 3, static_cast<usize>(std::unique(distinct.begin(), distinct.end()) - distinct.begin())});
        }
        std::vector<std::pair<usize, usize>> spans{{0, items.size()}};
        while (!spans.empty()) {
            const auto [begin, end] = spans.back();
            spans.pop_back();
            if (begin == end) continue;
            usize triangles = 0, corners = 0, most_triangles = 1, most_corners = 1;
            Vec3 lo = from[items[begin].piece].center, hi = lo;
            for (usize i = begin; i < end; ++i) {
                triangles += items[i].triangles;
                corners += items[i].corners;
                most_triangles = std::max(most_triangles, items[i].triangles);
                most_corners = std::max(most_corners, items[i].corners);
                const Vec3& p = from[items[i].piece].center;
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            if ((triangles <= k_cluster_max_triangles && corners <= k_cluster_max_vertices) || end - begin == 1) { // (a piece is never cut)
                Made m;
                m.refined = refined;
                for (usize i = begin; i < end; ++i) m.pieces.push_back(items[i].piece);
                into.push_back(std::move(m));
                continue;
            }
            // What a cluster holds for sure, whichever of these pieces go into it.
            const usize triangles_each = std::max<usize>(1, k_cluster_max_triangles / most_triangles) * most_triangles;
            const usize corners_each = std::max<usize>(1, k_cluster_max_vertices / most_corners) * most_corners;
            const usize clusters = std::max({usize{2}, (triangles + triangles_each - 1) / triangles_each, (corners + corners_each - 1) / corners_each});
            const usize half = clusters / 2;
            const Vec3 size = hi - lo;
            const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
            const auto before = [&](const Item& x, const Item& y) {
                const Vec3 &p = from[x.piece].center, &q = from[y.piece].center;
                const float a = axis == 0 ? p.x : axis == 1 ? p.y : p.z, b = axis == 0 ? q.x : axis == 1 ? q.y : q.z;
                return a < b || (a == b && x.piece < y.piece);
            };
            const auto at = [&](usize i) { return items.begin() + static_cast<std::ptrdiff_t>(i); };
            usize split = begin;
            if (triangles == most_triangles * (end - begin) && corners == most_corners * (end - begin)) { // (all alike: counted, not sorted)
                split = std::min(end - 1, begin + half * std::min(triangles_each / most_triangles, corners_each / most_corners));
                std::nth_element(at(begin), at(split), at(end), before);
            } else {
                std::sort(at(begin), at(end), before);
                usize t = 0, c = 0;
                while (split + 1 < end) {
                    t += items[split].triangles;
                    c += items[split].corners;
                    if (split > begin && (t > triangles_each * half || c > corners_each * half)) break;
                    ++split;
                }
            }
            spans.push_back({split, end});
            spans.push_back({begin, split});
        }
    };
    std::vector<Made> level;
    {
        std::vector<u32> all(piece_count);
        for (usize p = 0; p < piece_count; ++p) all[p] = static_cast<u32>(p);
        pack(pieces, std::move(all), -1, level);
    }
    std::vector<clodGroup> clod_groups;
    u32 depth = 0;
    usize pieces_before = std::numeric_limits<usize>::max();
    for (;;) {
        std::vector<Vec3> centers(pieces.size());
        for (usize p = 0; p < pieces.size(); ++p) centers[p] = pieces[p].center;
        // Groups of whole nearby clusters. (The pieces were put into groups and clusters anew at every
        // level until 2027-01-01: each new cluster then held pieces of many groups, had to be cut up by
        // them, and a wood from above was drawn in three million clusters of twelve triangles.)
        std::vector<Vec3> middles(level.size());
        std::vector<u32> order(level.size());
        for (usize c = 0; c < level.size(); ++c) {
            Vec3 sum{};
            for (const u32 p : level[c].pieces) sum = sum + centers[p];
            middles[c] = sum / static_cast<float>(level[c].pieces.size());
            order[c] = static_cast<u32>(c);
        }
        spatial_order(order, middles, per_group);
        std::vector<std::vector<Made>> groups; // this level's groups and their clusters
        for (usize g = 0; g < order.size(); g += per_group) {
            std::vector<Made>& group = groups.emplace_back();
            for (usize c = g; c < std::min(order.size(), g + per_group); ++c) group.push_back(std::move(level[order[c]]));
        }
        // The coarsest level: one group whose pieces are few, or would not merge further. (It used
        // to be the first level of one group, whatever it held: a twig of sixteen leaves had no
        // coarser level at all, and a crown never fewer than a group's worth of leaves, some
        // hundreds of triangles a tree however far.)
        const bool last = groups.size() <= 1 && (pieces.size() <= k_piece_fewest || pieces.size() >= pieces_before);
        pieces_before = pieces.size();
        std::vector<Piece> next;
        std::vector<Made> next_level;
        for (const std::vector<Made>& clusters : groups) {
            const u32 group_index = static_cast<u32>(out.groups.size());
            ClusterGroup group;
            group.depth = depth;
            group.first_cluster = static_cast<u32>(out.clusters.size());
            group.cluster_count = static_cast<u32>(clusters.size());
            Sphere bounds{};
            bool first = true;
            float error = 0.0f;
            std::vector<u32> members;
            const usize next_first = next.size();
            for (const Made& m : clusters) {
                Cluster cluster;
                cluster.first_index = static_cast<u32>(out.indices.size());
                for (const u32 p : m.pieces) {
                    out.indices.insert(out.indices.end(), pieces[p].indices.begin(), pieces[p].indices.end());
                    members.push_back(p);
                }
                cluster.triangle_count = (static_cast<u32>(out.indices.size()) - cluster.first_index) / 3;
                std::vector<u32> distinct(out.indices.begin() + cluster.first_index, out.indices.end());
                std::sort(distinct.begin(), distinct.end());
                cluster.vertex_count = static_cast<u32>(std::unique(distinct.begin(), distinct.end()) - distinct.begin());
                cluster.group = group_index;
                cluster.refined = m.refined;
                cluster.bounds = sphere_of(out.vertices, std::span<const u32>(out.indices).subspan(cluster.first_index));
                bounds = first ? cluster.bounds : merge(bounds, cluster.bounds);
                first = false;
                if (m.refined >= 0) {
                    const LodBounds& r = out.groups[static_cast<usize>(m.refined)].simplified;
                    bounds = merge(bounds, Sphere{r.center, r.radius});
                    error = std::max(error, r.error);
                }
                out.clusters.push_back(cluster);
            }
            if (last) {
                group.simplified = {bounds.center, bounds.radius, k_terminal_error};
            } else {
                // Its replacement: its pieces merged two by two (nearest together), each pair
                // into one at their middle (by area), shaped as the larger, as large as both.
                // Pairs: each piece left (in spatial order) with the nearest piece left after it.
                std::vector<u32> pairs = members;
                spatial_order(pairs, centers, 2);
                for (usize i = 0; i + 1 < pairs.size(); i += 2) {
                    usize best = i + 1;
                    float nearest = length_squared(centers[pairs[i + 1]] - centers[pairs[i]]);
                    for (usize j = i + 2; j < pairs.size(); ++j) {
                        const float d = length_squared(centers[pairs[j]] - centers[pairs[i]]);
                        if (d < nearest) {
                            nearest = d;
                            best = j;
                        }
                    }
                    std::swap(pairs[i + 1], pairs[best]);
                }
                // A pair much further apart than most (the stragglers greedy pairing leaves at the
                // end) is not merged: both pieces are kept for a coarser level, where they find
                // nearer partners, so one far pair does not hold the whole group back (k_piece_too_far).
                std::vector<float> apart;
                for (usize i = 0; i + 1 < pairs.size(); i += 2) apart.push_back(length(centers[pairs[i + 1]] - centers[pairs[i]]));
                std::vector<float> sorted = apart;
                std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2), sorted.end());
                const float too_far = sorted.empty() ? 0.0f : k_piece_too_far * sorted[sorted.size() / 2];
                for (usize i = 0; i < pairs.size(); i += 2) {
                    if (i + 1 >= pairs.size() || apart[i / 2] > too_far) {
                        for (usize k = i; k < std::min(i + 2, pairs.size()); ++k) {
                            Piece kept = pieces[pairs[k]];
                            error = std::max(error, kept.error);
                            next.push_back(std::move(kept));
                        }
                        continue;
                    }
                    const Piece& a = pieces[pairs[i]];
                    const Piece& b = pieces[pairs[i + 1]];
                    const Piece& big = a.area >= b.area ? a : b;
                    const float total = a.area + b.area;
                    const Vec3 center = total > 0.0f ? (a.center * a.area + b.center * b.area) / total : (a.center + b.center) * 0.5f;
                    // A leaf that stands for several is seen small (a few pixels across, or it
                    // would not have been merged): it keeps only its largest triangles, three in
                    // four at first and then half each time, down to two, grown to the same
                    // area. (All of a pack's leaf's eleven kept at every level, a far wood of them
                    // drew three times the triangles of the same wood thinned as a surface: the
                    // owner's machine, 2026-12-23.)
                    const usize had = big.indices.size() / 3;
                    const usize keep = std::max<usize>(std::min<usize>(had, k_piece_fewest_triangles),
                                                       big.error > 0.0f ? had / 2 : (3 * had + 3) / 4);
                    std::vector<u32> shape = big.indices;
                    float shape_area = big.area;
                    if (keep < had) {
                        std::vector<std::pair<float, u32>> by_area; // (area, triangle)
                        for (u32 t = 0; t < had; ++t) {
                            const Vec3& p = out.vertices[big.indices[3 * t]].position;
                            by_area.push_back({0.5f * length(cross(out.vertices[big.indices[3 * t + 1]].position - p,
                                                                  out.vertices[big.indices[3 * t + 2]].position - p)),
                                               t});
                        }
                        std::stable_sort(by_area.begin(), by_area.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
                        shape.clear();
                        shape_area = 0.0f;
                        for (usize k = 0; k < keep; ++k) {
                            const u32 t = by_area[k].second;
                            shape.insert(shape.end(), big.indices.begin() + 3 * t, big.indices.begin() + 3 * t + 3);
                            shape_area += by_area[k].first;
                        }
                    }
                    const float scale = shape_area > 0.0f ? std::sqrt(k_piece_area_kept * total / shape_area) : 1.0f;
                    Piece merged;
                    merged.indices.reserve(shape.size());
                    std::vector<std::pair<u32, u32>> copied; // big's vertex -> the new one
                    for (const u32 v : shape) {
                        auto it = std::find_if(copied.begin(), copied.end(), [v](const auto& c) { return c.first == v; });
                        if (it == copied.end()) {
                            Vertex vertex = out.vertices[v];
                            vertex.position = center + (vertex.position - big.center) * scale;
                            copied.push_back({v, static_cast<u32>(out.vertices.size())});
                            out.vertices.push_back(vertex);
                            it = copied.end() - 1;
                        }
                        merged.indices.push_back(it->second);
                    }
                    measure(out.vertices, merged);
                    // A crown of leaves looks the same with fewer, larger ones as long as each is a
                    // pixel or two (the cover is kept): the error grows with the piece's size, and
                    // with how far the originals' middles moved.
                    const float moved = std::max(length(a.center - center), length(b.center - center));
                    merged.error = std::max({a.error, b.error, piece_error(merged.radius, moved)});
                    error = std::max(error, merged.error);
                    next.push_back(std::move(merged));
                }
                group.simplified = {bounds.center, bounds.radius, error};
                std::vector<u32> made(next.size() - next_first);
                for (usize p = 0; p < made.size(); ++p) made[p] = static_cast<u32>(next_first + p);
                pack(next, std::move(made), static_cast<i32>(group_index), next_level);
            }
            out.groups.push_back(group);
            clodGroup cg{};
            cg.depth = static_cast<int>(depth);
            cg.simplified.center[0] = group.simplified.center.x;
            cg.simplified.center[1] = group.simplified.center.y;
            cg.simplified.center[2] = group.simplified.center.z;
            cg.simplified.radius = group.simplified.radius;
            cg.simplified.error = group.simplified.error;
            clod_groups.push_back(cg);
        }
        if (last) break;
        pieces = std::move(next);
        level = std::move(next_level);
        ++depth;
    }
    out.levels = depth + 1;
    const usize node_width = 8;
    std::vector<clodNode> nodes(clodBuildHierarchyBound(clod_groups.size(), node_width, out.levels));
    nodes.resize(clodBuildHierarchy(nodes.data(), clod_groups.data(), clod_groups.size(), node_width, out.levels));
    for (const clodNode& n : nodes) out.nodes.push_back({to_bounds(n.bounds), n.group, n.child_offset, n.child_count});
    const meshopt_Bounds all = meshopt_computeSphereBounds(&out.vertices[0].position.x, out.vertices.size(), sizeof(Vertex), nullptr, 0);
    out.bounds = {{all.center[0], all.center[1], all.center[2]}, all.radius};
    return out;
}

GroupLinks link_groups(const ClusterMesh& mesh) {
    const usize n = mesh.groups.size();
    // (child, parent) pairs, one per distinct link.
    std::vector<std::pair<u32, u32>> links;
    for (const Cluster& c : mesh.clusters) {
        if (c.refined >= 0) {
            links.push_back({static_cast<u32>(c.refined), c.group});
        }
    }
    std::sort(links.begin(), links.end());
    links.erase(std::unique(links.begin(), links.end()), links.end());
    GroupLinks out;
    out.parent_offsets.assign(n + 1, 0);
    out.child_offsets.assign(n + 1, 0);
    for (const auto& [child, parent] : links) {
        ++out.parent_offsets[child + 1];
        ++out.child_offsets[parent + 1];
    }
    for (usize g = 0; g < n; ++g) {
        out.parent_offsets[g + 1] += out.parent_offsets[g];
        out.child_offsets[g + 1] += out.child_offsets[g];
    }
    out.parents.resize(links.size());
    out.children.resize(links.size());
    std::vector<u32> parent_fill(out.parent_offsets.begin(), out.parent_offsets.end() - 1);
    std::vector<u32> child_fill(out.child_offsets.begin(), out.child_offsets.end() - 1);
    for (const auto& [child, parent] : links) {
        out.parents[parent_fill[child]++] = parent;
        out.children[child_fill[parent]++] = child;
    }
    return out;
}

} // namespace giant::geometry
