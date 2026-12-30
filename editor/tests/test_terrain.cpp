// Terrain in the editor: tile meshes, drawing by cell, and the commands.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/scene_ground.h"
#include "../src/scene_render.h"
#include "../src/terrain_brush_tool.h"
#include "../src/ground_relief.h"
#include "../src/terrain_meshes.h"
#include "../src/world_streaming.h"

#include "../src/ground_scan.h"
#include "giant/core/text.h"
#include "giant_test.h"

#include "giant/rhi/rhi.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <fstream>
#include <chrono>
#include <limits>
#include <map>
#include <set>
#include <random>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using world::CellCoord;
using world::Terrain;

namespace {

Terrain::Heights hills_tile(const Terrain& t, CellCoord c, u32 seed = 1) {
    world::HillsSettings h;
    h.amplitude = 15.0f;
    h.size = 60.0f;
    h.seed = seed;
    const usize n = t.samples();
    Terrain::Heights out(n * n);
    for (usize j = 0; j < n; ++j) {
        for (usize i = 0; i < n; ++i) {
            out[j * n + i] = world::hills_height(h, c.x * 64.0 + static_cast<double>(i) * t.spacing(),
                                                 c.z * 64.0 + static_cast<double>(j) * t.spacing());
        }
    }
    return out;
}

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TerrainMeshes terrain{nullptr};
    WorldStreaming world;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.terrain_meshes = &terrain;
        state.world = &world;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
};

} // namespace

GIANT_TEST("terrain meshes: a tile's surface meets its neighbours' exactly") {
    Terrain t;
    t.set_samples(16);
    const CellCoord a{0, 0}, b{1, 0}, c{0, 1};
    t.set(a, hills_tile(t, a));
    t.set(b, hills_tile(t, b));
    t.set(c, hills_tile(t, c));
    const TileSurface sa = tile_surface(tile_heights(t, a));
    const TileSurface sb = tile_surface(tile_heights(t, b));
    const TileSurface sc = tile_surface(tile_heights(t, c));
    const u32 row = 17;
    GIANT_CHECK(sa.mesh.vertices.size() == row * row && sa.mesh.indices.size() == 16u * 16u * 6u);
    // a's far x edge is b's near one: same place (in world space) and normal.
    for (u32 j = 0; j < row; ++j) {
        const geometry::Vertex& va = sa.mesh.vertices[j * row + 16];
        const geometry::Vertex& vb = sb.mesh.vertices[j * row + 0];
        GIANT_CHECK(va.position.x == 64.0f && vb.position.x == 0.0f);
        GIANT_CHECK(va.position.y == vb.position.y && va.position.z == vb.position.z);
        GIANT_CHECK(va.normal == vb.normal);
        GIANT_CHECK(sa.edge[j * row + 16] == 1 && sb.edge[j * row] == 1);
    }
    for (u32 i = 0; i < row; ++i) {
        const geometry::Vertex& va = sa.mesh.vertices[16 * row + i];
        const geometry::Vertex& vc = sc.mesh.vertices[i];
        GIANT_CHECK(va.position.y == vc.position.y && va.normal == vc.normal);
    }
    GIANT_CHECK(sa.edge[row + 1] == 0);
    // The surface is height_at's: vertices and the middle of triangles.
    for (const auto& v : sa.mesh.vertices) {
        if (const auto h = t.height_at(v.position.x, v.position.z)) { // (64, 64) is in the missing (1, 1)
            GIANT_CHECK(std::fabs(*h - v.position.y) < 1e-4);
        }
    }
    GIANT_CHECK(sa.mesh.vertices[row + 1].normal.y > 0.0f); // faces up
    // Counter-clockwise from above: every triangle's normal points up.
    for (usize k = 0; k < sa.mesh.indices.size(); k += 3) {
        const Vec3 p0 = sa.mesh.vertices[sa.mesh.indices[k]].position;
        const Vec3 p1 = sa.mesh.vertices[sa.mesh.indices[k + 1]].position;
        const Vec3 p2 = sa.mesh.vertices[sa.mesh.indices[k + 2]].position;
        GIANT_CHECK(cross(p1 - p0, p2 - p0).y > 0.0f);
    }
}

GIANT_TEST("terrain meshes: edge vertices survive every level of detail") {
    Terrain t; // 64 samples: enough triangles for several levels
    const CellCoord a{3, -2};
    t.set(a, hills_tile(t, a));
    const TileSurface s = tile_surface(tile_heights(t, a));
    const geometry::ClusterMesh m = geometry::build_clusters(s.mesh, s.edge);
    GIANT_CHECK(m.levels >= 3);
    // The edge as a set of points; each level's clusters must keep all of
    // them (a neighbour drawn at another level meets the same points).
    std::set<std::pair<float, float>> edge;
    for (usize v = 0; v < s.mesh.vertices.size(); ++v) {
        if (s.edge[v] != 0) edge.insert({s.mesh.vertices[v].position.x, s.mesh.vertices[v].position.z});
    }
    GIANT_CHECK(edge.size() == 4u * 64u);
    for (u32 depth = 0; depth < m.levels; ++depth) {
        std::set<std::pair<float, float>> seen;
        for (const geometry::ClusterGroup& g : m.groups) {
            if (g.depth != depth) continue;
            for (u32 c = g.first_cluster; c < g.first_cluster + g.cluster_count; ++c) {
                const geometry::Cluster& cl = m.clusters[c];
                for (u32 k = 0; k < cl.triangle_count * 3; ++k) {
                    const Vec3 p = m.vertices[m.indices[cl.first_index + k]].position;
                    if (edge.contains({p.x, p.z})) seen.insert({p.x, p.z});
                }
            }
        }
        GIANT_CHECK(seen.size() == edge.size());
    }
    // Without locks the coarsest level drops edge points (what the lock is for).
    const geometry::ClusterMesh loose = geometry::build_clusters(s.mesh);
    usize coarse = 0;
    for (const geometry::Cluster& cl : loose.clusters) {
        if (loose.groups[cl.group].depth + 1 != loose.levels) continue;
        coarse += cl.triangle_count;
    }
    usize coarse_locked = 0;
    for (const geometry::Cluster& cl : m.clusters) {
        if (m.groups[cl.group].depth + 1 == m.levels) coarse_locked += cl.triangle_count;
    }
    GIANT_CHECK(coarse < coarse_locked);
}

GIANT_TEST("terrain meshes: with skirts a far tile thins to under two hundred triangles, its walls whole, its edges meeting at locked points") {
    Terrain t; // 64 samples
    const CellCoord a{3, -2};
    const CellCoord b{4, -2};
    t.set(a, hills_tile(t, a));
    t.set(b, hills_tile(t, b));
    TileHeights ha = tile_heights(t, a);
    TileHeights hb = tile_heights(t, b);
    ha.skirt = hb.skirt = 8.0f;
    const TileSurface sa = tile_surface(ha);
    const TileSurface sb = tile_surface(hb);
    const u32 row = 65;
    // Every 8th edge sample locked (corners too), the same on both sides of the shared edge,
    // and the skirt's bottom under each.
    usize top = 0;
    for (u32 j = 0; j < row; ++j) {
        GIANT_CHECK((sa.edge[j * row + 64] == 1) == (j % 8 == 0));
        GIANT_CHECK(sa.edge[j * row + 64] == sb.edge[j * row]);
    }
    for (usize v = 0; v < usize{row} * row; ++v) top += sa.edge[v] == 1;
    GIANT_CHECK(top == 4u * 8u);
    // (Two bottoms under each span, each at its own height, all locked; and the wall's twin of each
    // edge top, a corner's one for each of its edges, locked as its top is.)
    usize bottom = 0, twin = 0, twin_locked = 0;
    for (usize v = usize{row} * row; v < sa.edge.size(); ++v) {
        const Vec3 p = sa.mesh.vertices[v].position;
        const usize under = usize{static_cast<u32>(p.z)} * row + static_cast<u32>(p.x);
        if (p.y == sa.mesh.vertices[under].position.y) {
            ++twin;
            twin_locked += sa.edge[v] == 1;
            // (The top's normal, its own uv: a seam the ground's shading never sees.)
            GIANT_CHECK(sa.edge[v] == sa.edge[under] && sa.mesh.vertices[v].normal == sa.mesh.vertices[under].normal &&
                        sa.mesh.vertices[v].uv.u != sa.mesh.vertices[under].uv.u);
        } else {
            bottom += sa.edge[v] == 1;
        }
    }
    GIANT_CHECK(sa.mesh.vertices.size() == usize{row} * row + 4u * 8u * 2u + 4u * 65u);
    GIANT_CHECK(bottom == 4u * 8u * 2u && twin == 4u * 65u && twin_locked == 4u * 9u);
    // The locked points survive every level, and the farthest is small.
    const geometry::ClusterMesh m = geometry::build_clusters(sa.mesh, sa.edge, geometry::Growing{false, {}});
    usize farthest = 0;
    for (const geometry::Cluster& cl : m.clusters) {
        if (m.groups[cl.group].depth + 1 == m.levels) farthest += cl.triangle_count;
    }
    std::printf("    farthest level: %zu triangles (of %u)\n", farthest, m.source_triangles);
    GIANT_CHECK(farthest <= 200);
    // (The skirt's bottom may thin further: it only has to hang below the edge.)
    std::set<float> tops;
    for (u32 j = 0; j < row; j += 8) tops.insert(sa.mesh.vertices[j * row + 64].position.y);
    for (u32 depth = 0; depth < m.levels; ++depth) {
        std::set<float> seen;
        for (const geometry::Cluster& cl : m.clusters) {
            if (m.groups[cl.group].depth != depth) continue;
            for (u32 k = 0; k < cl.triangle_count * 3; ++k) {
                const geometry::Vertex& v = m.vertices[m.indices[cl.first_index + k]];
                if (v.position.x == 64.0f && std::fmod(v.position.z, 8.0f) == 0.0f && tops.contains(v.position.y)) seen.insert(v.position.y);
            }
        }
        GIANT_CHECK(seen == tops); // each of the far edge's 9 locked points
    }
    // At every level the far edge's wall is whole, facing out of the tile (from inside it is
    // under the ground), and the top covers the whole tile.
    const auto measure = [&](u32 depth, double& outward, double& inward, double& ground) {
        outward = inward = ground = 0.0;
        for (const geometry::Cluster& cl : m.clusters) {
            if (m.groups[cl.group].depth != depth) continue;
            for (u32 k = 0; k < cl.triangle_count * 3; k += 3) {
                const Vec3 p0 = m.vertices[m.indices[cl.first_index + k]].position;
                const Vec3 p1 = m.vertices[m.indices[cl.first_index + k + 1]].position;
                const Vec3 p2 = m.vertices[m.indices[cl.first_index + k + 2]].position;
                const Vec3 c = cross(p1 - p0, p2 - p0);
                if (p0.x == 64.0f && p1.x == 64.0f && p2.x == 64.0f) {
                    (c.x > 0.0f ? outward : inward) += 0.5 * std::fabs(static_cast<double>(c.x));
                } else if (c.y > 0.0f) {
                    ground += 0.5 * static_cast<double>(c.y); // (area seen from above)
                }
            }
        }
    };
    double wall_out = 0.0, wall_in = 0.0, ground0 = 0.0;
    measure(0, wall_out, wall_in, ground0);
    GIANT_CHECK(wall_out > 8.0 * 64.0 && wall_in == 0.0 && std::fabs(ground0 - 64.0 * 64.0) < 1e-2);
    for (u32 depth = 1; depth < m.levels; ++depth) {
        double out = 0.0, in = 0.0, ground = 0.0;
        measure(depth, out, in, ground);
        GIANT_CHECK(out > 0.9 * wall_out && in == 0.0); // (the tops thin; the bottom stays)
        GIANT_CHECK(std::fabs(ground - 64.0 * 64.0) < 1.0);
    }
    // On rough ground (2 m noise sample to sample) no level mixes ground and wall in one
    // triangle: the ground never dips into its skirt, and the walls stay whole.
    {
        TileHeights rough = tile_heights(t, a);
        rough.skirt = 8.0f;
        u32 seed = 12345;
        for (float& y : rough.heights) {
            seed = seed * 1664525u + 1013904223u;
            y += 4.0f * (static_cast<float>(seed >> 8) / 16777216.0f - 0.5f);
        }
        const TileSurface sr = tile_surface(rough);
        const geometry::ClusterMesh mr = geometry::build_clusters(sr.mesh, sr.edge, geometry::Growing{false, {}});
        std::set<std::tuple<float, float, float>> bottoms; // (not the tops' twins)
        for (usize v = usize{row} * row; v < sr.mesh.vertices.size(); ++v) {
            const Vec3 p = sr.mesh.vertices[v].position;
            if (p.y != sr.mesh.vertices[usize{static_cast<u32>(p.z)} * row + static_cast<u32>(p.x)].position.y) {
                bottoms.insert({p.x, p.y, p.z});
            }
        }
        bool mixed = false;
        for (const geometry::Cluster& cl : mr.clusters) {
            for (u32 k = 0; k < cl.triangle_count * 3; k += 3) {
                const Vec3 p0 = mr.vertices[mr.indices[cl.first_index + k]].position;
                const Vec3 p1 = mr.vertices[mr.indices[cl.first_index + k + 1]].position;
                const Vec3 p2 = mr.vertices[mr.indices[cl.first_index + k + 2]].position;
                if (std::fabs(cross(p1 - p0, p2 - p0).y) < 1e-4f) continue; // (a wall's)
                for (const Vec3& p : {p0, p1, p2}) mixed = mixed || bottoms.contains({p.x, p.y, p.z});
            }
        }
        GIANT_CHECK(!mixed);
    }
    // A hollow across the edge (a river bed's), a cliff step in one sample, a notch: no wall stands
    // above the edge at any level (a fin there drew a dark sun-shadow line along the tile's edge).
    const auto hollow_at = [](float z) { return 0.02f * (z - 20.0f) * (z - 20.0f); };
    const auto cliff_at = [](float z) { return z < 3.5f || (z > 12.5f && z < 19.5f) ? 0.0f : 30.0f; };
    // (A one-sample notch in flat ground that lies on a diagonal between the span's corners.)
    const auto notch_at = [](float z) { return z == 11.0f ? 0.0f : 5.0f; };
    for (const auto& ground_at : {std::function<float(float)>(hollow_at), std::function<float(float)>(cliff_at),
                                  std::function<float(float)>(notch_at)}) {
        TileHeights hollow = tile_heights(t, a);
        hollow.skirt = 5.0f;
        const u32 side = 64 + 3;
        for (u32 j = 0; j < side; ++j) {
            for (u32 i = 0; i < side; ++i) hollow.heights[j * side + i] = ground_at(static_cast<float>(j) - 1.0f);
        }
        const TileSurface sw = tile_surface(hollow);
        const geometry::ClusterMesh mw = geometry::build_clusters(sw.mesh, sw.edge, geometry::Growing{false, {}});
        // How far the wall at x 64 rises over the edge: the line through the level's own tops there.
        const auto above = [&](const std::vector<geometry::Vertex>& vertices, std::span<const u32> indices) {
            std::map<float, float> edge; // z -> top
            for (const u32 v : indices) {
                const Vec3 p = vertices[v].position;
                if (p.x == 64.0f && std::fabs(p.y - ground_at(p.z)) < 1e-3f) edge[p.z] = p.y;
            }
            const auto edge_at = [&](float z) {
                auto hi = edge.lower_bound(z);
                if (hi == edge.end()) return std::prev(hi)->second;
                if (hi == edge.begin() || hi->first == z) return hi->second;
                const auto lo = std::prev(hi);
                return lo->second + (hi->second - lo->second) * (z - lo->first) / (hi->first - lo->first);
            };
            float worst = 0.0f;
            for (usize k = 0; k + 2 < indices.size(); k += 3) {
                const Vec3 p0 = vertices[indices[k]].position;
                const Vec3 p1 = vertices[indices[k + 1]].position;
                const Vec3 p2 = vertices[indices[k + 2]].position;
                if (p0.x != 64.0f || p1.x != 64.0f || p2.x != 64.0f) continue;
                // The triangle's top at every top's z it spans (the edge bends only there) and at its corners.
                const float lo = std::min({p0.z, p1.z, p2.z}), hi = std::max({p0.z, p1.z, p2.z});
                std::vector<float> zs{p0.z, p1.z, p2.z};
                for (const auto& [z, y] : edge) {
                    if (z > lo && z < hi) zs.push_back(z);
                }
                for (const float z : zs) {
                    float wall_top = -1e30f;
                    for (const auto& [a0, a1] : {std::pair{p0, p1}, std::pair{p1, p2}, std::pair{p2, p0}}) {
                        if (a0.z == a1.z) {
                            if (a0.z == z) wall_top = std::max({wall_top, a0.y, a1.y});
                        } else if ((z - a0.z) * (z - a1.z) <= 0.0f) {
                            wall_top = std::max(wall_top, a0.y + (a1.y - a0.y) * (z - a0.z) / (a1.z - a0.z));
                        }
                    }
                    worst = std::max(worst, wall_top - edge_at(z));
                }
            }
            return worst;
        };
        GIANT_CHECK(above(sw.mesh.vertices, sw.mesh.indices) < 1e-3f);
        for (u32 depth = 0; depth < mw.levels; ++depth) {
            std::vector<u32> level;
            for (const geometry::Cluster& cl : mw.clusters) {
                if (mw.groups[cl.group].depth != depth) continue;
                level.insert(level.end(), mw.indices.begin() + cl.first_index,
                             mw.indices.begin() + cl.first_index + cl.triangle_count * 3);
            }
            GIANT_CHECK(above(mw.vertices, level) < 1e-3f);
        }
    }
    // A hole on the edge: the span it is in keeps a wall under each step that has ground, its
    // tops locked, so the hole's outline is the same from both tiles.
    {
        TileHeights holed = tile_heights(t, a);
        holed.skirt = 8.0f;
        const u32 side = 64 + 3;
        holed.heights[(1 + 10) * side + (1 + 64)] = std::numeric_limits<float>::quiet_NaN(); // edge vertex (64, 10)
        const TileSurface sh = tile_surface(holed);
        for (u32 j = 8; j <= 16; ++j) GIANT_CHECK((sh.edge[j * row + 64] == 1) == (j != 10));
        GIANT_CHECK(sh.edge[20 * row + 64] == geometry::k_vertex_seam && sh.edge[24 * row + 64] == 1); // (other spans as before)
    }
    // Without skirts every edge vertex stays locked (tiles meet exactly).
    ha.skirt = 0.0f;
    const TileSurface bare = tile_surface(ha);
    usize locked = 0;
    for (u8 e : bare.edge) locked += e != 0;
    GIANT_CHECK(locked == 4u * 64u);
}

GIANT_TEST("terrain meshes: a loading screen's extra workers build the same meshes") {
    Terrain t;
    t.set_samples(8);
    for (i32 z = 0; z < 5; ++z) {
        for (i32 x = 0; x < 5; ++x) t.set({x, z}, Terrain::Heights(64, static_cast<float>(x + z)));
    }
    TerrainMeshes own(nullptr);
    own.finish(t);
    TerrainMeshes more(nullptr);
    more.more_workers = 3;
    more.finish(t);
    // Three builds in five went to the three more (two are its own), and what was built is the same.
    GIANT_CHECK(own.handed_to_more_workers() == 0 && more.handed_to_more_workers() == 15);
    GIANT_CHECK(more.stats().tiles == 25 && more.stats().building == 0 && more.stats().built == 25);
    GIANT_CHECK(more.stats().triangles == own.stats().triangles);
    // In play again: its own two only.
    more.more_workers = 0;
    t.modify({2, 2})->at(9) = 40.0f;
    more.finish(t);
    GIANT_CHECK(more.stats().built > 25 && more.stats().building == 0 && more.handed_to_more_workers() == 15);
}

GIANT_TEST("terrain meshes: built off the main thread, a change rebuilds its neighbours") {
    Terrain t;
    t.set_samples(8);
    for (i32 z = 0; z < 3; ++z) {
        for (i32 x = 0; x < 3; ++x) t.set({x, z}, Terrain::Heights(64, 1.0f));
    }
    TerrainMeshes m(nullptr);
    m.start_ms_per_frame = TerrainMeshes::k_loading_start_ms; // (counts are checked here; the time has a test of its own)
    m.update(t);
    GIANT_CHECK(m.stats().building == 9 && m.stats().tiles == 0);
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 9 && m.stats().building == 0 && m.stats().built == 9);
    GIANT_CHECK(m.stats().triangles == 9u * 8u * 8u * 2u);
    GIANT_CHECK(m.take_changed().size() == 9 && m.take_changed().empty());

    // A sample inside a tile: only that tile's mesh reads it.
    t.modify({0, 0})->at(0) = 4.0f;
    m.finish(t);
    GIANT_CHECK(m.stats().built == 10);
    GIANT_CHECK((m.take_changed() == std::vector<CellCoord>{CellCoord{0, 0}}));
    // Its far corner sample: the three tiles around that corner read it too.
    t.modify({0, 0})->at(63) = 4.0f;
    m.finish(t);
    GIANT_CHECK(m.stats().built == 14);
    std::vector<CellCoord> changed = m.take_changed();
    GIANT_CHECK(changed.size() == 4);
    GIANT_CHECK(std::find(changed.begin(), changed.end(), CellCoord{1, 1}) != changed.end());
    GIANT_CHECK(std::find(changed.begin(), changed.end(), CellCoord{2, 0}) == changed.end());

    // Removed: its mesh goes, and neighbours that read it rebuild.
    t.remove({1, 1});
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 8 && m.stats().building == 0 && m.stats().built > 14);
    changed = m.take_changed();
    GIANT_CHECK(std::find(changed.begin(), changed.end(), CellCoord{1, 1}) != changed.end());

    // A copy (a scene put back by undo, say) with the same heights builds nothing.
    const u64 built = m.stats().built;
    Terrain fresh = t;
    m.update(fresh);
    GIANT_CHECK(m.stats().building == 0 && m.stats().in_flight == 0);
    m.finish(fresh);
    GIANT_CHECK(m.stats().built == built && m.take_changed().empty());

    // Builds are budgeted per frame and in flight; uploads per frame.
    for (auto& [c, h] : fresh.tiles()) fresh.modify(c)->at(9) = 2.0f;
    m.builds_per_frame = 2;
    m.update(fresh);
    GIANT_CHECK(m.stats().in_flight == 2 && m.stats().building == 8);
    m.builds_per_frame = 8;
    m.builds_in_flight = 3;
    m.update(fresh);
    GIANT_CHECK(m.stats().in_flight - m.stats().arrived <= 3); // (on the workers; those built wait apart)
    m.builds_in_flight = 8;
    m.uploads_per_frame = 1;
    for (int frame = 0; frame < 20000 && m.stats().building > 0; ++frame) {
        const u64 before = m.stats().built;
        m.update(fresh);
        GIANT_CHECK(m.stats().built - before <= 1);
        std::this_thread::sleep_for(std::chrono::microseconds(500)); // a frame's worth of time for the workers
    }
    GIANT_CHECK(m.stats().building == 0 && m.stats().built == built + 8);

    // Uploads are budgeted by time too: with eight arrived and a clock that says each look at it
    // is 0.2 ms later, a frame with 0.5 ms takes three (one always, then while under its time).
    for (auto& [c, h] : fresh.tiles()) fresh.modify(c)->at(9) = 3.0f;
    m.uploads_per_frame = 0; // (none taken while all eight are built)
    m.builds_in_flight = 3;  // (three at once: those built and waiting for an upload hold no build's place)
    for (int frame = 0; frame < 20000 && m.stats().arrived < 8; ++frame) {
        m.update(fresh);
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    GIANT_CHECK(m.stats().arrived == 8 && m.stats().in_flight == 8);
    m.builds_in_flight = 8;
    double clock_ms = 0.0;
    m.clock = [&clock_ms] { return clock_ms += 0.2; };
    m.uploads_per_frame = 8;
    m.upload_ms_per_frame = 0.5f;
    u64 before = m.stats().built;
    m.update(fresh);
    GIANT_CHECK(m.stats().built - before == 3);
    {
        // The update's parts by the same clock (0.2 ms a reading): the uploads' four readings, one each for the rest.
        const TerrainMeshes::PartsMs& parts = m.last_parts_ms();
        const auto near_ms = [](float ms, float expected) { return std::abs(ms - expected) < 0.01f; };
        GIANT_CHECK(near_ms(parts.changes, 0.2f) && near_ms(parts.uploads, 0.8f) && near_ms(parts.swaps, 0.2f) &&
                    near_ms(parts.starts, 0.2f));
    }
    m.upload_ms_per_frame = 0.0f; // no time at all: still one a frame, so they always come
    before = m.stats().built;
    m.update(fresh);
    GIANT_CHECK(m.stats().built - before == 1);
    m.upload_ms_per_frame = TerrainMeshes::k_loading_upload_ms; // behind a loading screen: the rest at once
    before = m.stats().built;
    m.update(fresh);
    GIANT_CHECK(m.stats().built - before == 4);
    GIANT_CHECK(m.stats().building == 0 && m.stats().built == built + 16);
    // finish() waits for no clock, and leaves the budget as it was.
    for (auto& [c, h] : fresh.tiles()) fresh.modify(c)->at(9) = 4.0f;
    m.upload_ms_per_frame = 0.0f;
    m.finish(fresh);
    GIANT_CHECK(m.stats().built == built + 24 && m.upload_ms_per_frame == 0.0f);
}

GIANT_TEST("terrain meshes: new tiles settle before building; changed ones do not wait; drops are budgeted") {
    Terrain t;
    t.set_samples(8);
    TerrainMeshes m(nullptr);
    m.settle_frames = 3;
    m.start_ms_per_frame = TerrainMeshes::k_loading_start_ms; // (counts are checked here; the time has a test of its own)
    m.update(t); // a terrain new to it: everything is looked at at once
    // A row of tiles arriving one a frame (a world streaming in): each builds once.
    for (i32 x = 0; x < 6; ++x) {
        t.set({x, 0}, Terrain::Heights(64, 1.0f));
        m.update(t);
    }
    GIANT_CHECK(m.stats().in_flight <= 2); // the first ones, whose neighbours are all in
    for (int frame = 0; frame < 20000 && m.stats().building > 0; ++frame) {
        m.update(t);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    GIANT_CHECK(m.stats().tiles == 6 && m.stats().built == 6);
    // A change to a tile already there starts at once.
    t.modify({2, 0})->at(10) = 3.0f;
    m.update(t);
    GIANT_CHECK(m.stats().in_flight == 1);
    m.finish(t);
    GIANT_CHECK(m.stats().built == 7);
    // Many tiles going at once are dropped a few a frame (drops_per_frame), builds or not.
    for (i32 z = 1; z < 11; ++z) {
        for (i32 x = 0; x < 10; ++x) t.set({x, z}, Terrain::Heights(64, 1.0f));
    }
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 106);
    m.drops_per_frame = 16;
    m.uploads_per_frame = 0; // (the first row's tiles are built again, their neighbours gone: not swapped in meanwhile)
    m.take_changed();
    for (i32 z = 1; z < 11; ++z) {
        for (i32 x = 0; x < 10; ++x) t.remove({x, z});
    }
    m.update(t);
    // (Not drawn from the frame they went in; their meshes freed sixteen a frame.)
    GIANT_CHECK(m.stats().tiles == 6 && m.stats().gone == 100 - 16 && !m.drawn({3, 3}) && m.drawn({3, 0}));
    {
        const std::vector<CellCoord> changed = m.take_changed();
        GIANT_CHECK(std::count(changed.begin(), changed.end(), CellCoord{3, 3}) == 1); // (said once, as it went)
    }
    m.update(t);
    GIANT_CHECK(m.stats().gone == 100 - 32 && m.take_changed().empty());
    // One back before its mesh is freed is drawn again as it was.
    m.uploads_per_frame = 8;
    m.take_changed();
    t.set({9, 10}, Terrain::Heights(64, 1.0f));
    m.start_ms_per_frame = 0.0f; // (one mesh freed a frame, one tile looked at)
    m.drops_per_frame = 1;
    m.update(t);
    GIANT_CHECK(m.drawn({9, 10}) && m.stats().tiles == 7);
    m.drops_per_frame = 16;
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 7 && m.stats().gone == 0 && m.drawn({9, 10}));
    t.remove({9, 10});
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 6 && m.stats().gone == 0);
    // A whole terrain put in its place (an undo, a scene opened) without some of the tiles: those
    // are let go in the first update, not when the queue gets to them.
    Terrain other = t;
    other.remove({0, 0});
    other.remove({1, 0});
    m.drops_per_frame = 0;
    m.update(other);
    GIANT_CHECK(m.last_changes().all && !m.drawn({0, 0}) && !m.drawn({1, 0}) && m.drawn({2, 0}));
    GIANT_CHECK(m.stats().tiles == 4 && m.stats().gone == 2);
    // ...and the first terrain back before they are freed: drawn again.
    m.update(t);
    GIANT_CHECK(m.last_changes().all && m.drawn({0, 0}) && m.drawn({1, 0}) && m.stats().gone == 0);
    m.drops_per_frame = 16;
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 6 && m.stats().gone == 0 && m.stats().building == 0);

}

// Looking at queued tiles, starting builds and freeing the meshes of tiles gone are held to a
// frame's time as well as to their counts: 64 looks, or 64 meshes freed, in one frame were the
// slowest part of a frame at speed.
GIANT_TEST("terrain meshes: looks, starts and drops are budgeted by time; one of each always comes") {
    Terrain t;
    t.set_samples(8);
    for (i32 z = 0; z < 6; ++z) {
        for (i32 x = 0; x < 6; ++x) t.set({x, z}, Terrain::Heights(64, 1.0f));
    }
    TerrainMeshes m(nullptr);
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 36 && m.stats().building == 0);
    GIANT_CHECK(m.start_ms_per_frame == TerrainMeshes::k_start_ms); // (play's, unless told)
    double clock_ms = 0.0;
    m.clock = [&clock_ms] { return clock_ms += 0.2; }; // (each look at the clock is 0.2 ms later)
    m.uploads_per_frame = 0;                           // (built ones wait: the counts below stay put)
    m.builds_per_frame = m.builds_in_flight = 30;
    // Every tile changed: 36 to look at. With 0.5 ms, three are looked at and started (one
    // always, then while under the time), not thirty.
    for (auto& [c, h] : t.tiles()) t.modify(c)->at(9) = 2.0f;
    m.update(t);
    GIANT_CHECK(m.stats().in_flight == 3 && m.stats().building == 36);
    // No time at all: still one a frame.
    m.start_ms_per_frame = 0.0f;
    m.update(t);
    GIANT_CHECK(m.stats().in_flight == 4);
    m.update(t);
    GIANT_CHECK(m.stats().in_flight == 5);
    // Behind a loading screen: as many as the counts allow.
    m.set_budgets(true, 30);
    GIANT_CHECK(m.start_ms_per_frame == TerrainMeshes::k_loading_start_ms);
    m.uploads_per_frame = 0;
    m.update(t);
    GIANT_CHECK(m.stats().in_flight - m.stats().arrived == 30); // (on the workers: those built meanwhile hold no place)
    // finish() waits for no clock, and leaves the budget as it was.
    m.start_ms_per_frame = 0.0f;
    m.finish(t);
    GIANT_CHECK(m.stats().building == 0 && m.stats().tiles == 36 && m.start_ms_per_frame == 0.0f);

    // Every tile gone: none is drawn from that frame on, and 36 meshes are to be freed, for half
    // the time: with 0.5 ms two a frame (the second reading is past 0.25), with none one, then the rest.
    m.take_changed();
    for (i32 z = 0; z < 6; ++z) {
        for (i32 x = 0; x < 6; ++x) t.remove({x, z});
    }
    m.start_ms_per_frame = 0.5f;
    m.update(t);
    GIANT_CHECK(m.stats().tiles == 0 && m.stats().gone == 34 && m.take_changed().size() == 36);
    m.start_ms_per_frame = 0.0f;
    m.update(t);
    GIANT_CHECK(m.stats().gone == 33);
    m.set_budgets(false, TerrainMeshes::k_per_frame); // (play's again: 0.5 ms)
    GIANT_CHECK(m.start_ms_per_frame == TerrainMeshes::k_start_ms);
    m.update(t);
    GIANT_CHECK(m.stats().gone == 31);
    m.start_ms_per_frame = TerrainMeshes::k_loading_start_ms;
    m.update(t);
    GIANT_CHECK(m.stats().gone == 0 && m.stats().building == 0 && m.take_changed().empty());
    {
        // The part's time by the same clock: its first reading, one after each of the two
        // freed, and the last.
        m.start_ms_per_frame = 0.5f;
        for (i32 x = 0; x < 6; ++x) t.set({x, 0}, Terrain::Heights(64, 1.0f));
        m.finish(t);
        for (i32 x = 0; x < 6; ++x) t.remove({x, 0});
        m.update(t);
        GIANT_CHECK(m.stats().gone == 4);
        GIANT_CHECK(std::abs(m.last_parts_ms().starts - 0.6f) < 0.01f);
        m.finish(t);
    }
    // Entries passed over (tiles settling) are no looks, yet the clock is read every 64 of them:
    // 70 new tiles, none ready to be looked at, and the part's time is three readings' (0.4).
    m.settle_frames = 1000;
    for (i32 x = 0; x < 70; ++x) t.set({x, 20}, Terrain::Heights(64, 1.0f));
    m.update(t);
    GIANT_CHECK(m.stats().in_flight == 0 && m.stats().building == 70);
    GIANT_CHECK(std::abs(m.last_parts_ms().starts - 0.4f) < 0.01f);
    // ...and with the time up from passing over alone, the first tile ready is still looked at.
    m.start_ms_per_frame = 0.0f;
    m.settle_frames = 0;
    t.set({0, 40}, Terrain::Heights(64, 1.0f)); // (behind the seventy in the queue, and ready at once)
    m.update(t);
    GIANT_CHECK(m.stats().in_flight == 1);
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 71 && m.stats().gone == 0 && m.stats().building == 0);
    // The share for a frame's length: play's at 120 and 60 a second, 4% of a longer frame, never over 2 ms.
    GIANT_CHECK(TerrainMeshes::start_ms_for(8.33f) == 0.5f && std::abs(TerrainMeshes::start_ms_for(16.7f) - 0.668f) < 0.001f);
    GIANT_CHECK(std::abs(TerrainMeshes::start_ms_for(33.3f) - 1.332f) < 0.001f && TerrainMeshes::start_ms_for(500.0f) == 2.0f);
    GIANT_CHECK(TerrainMeshes::start_ms_for(0.0f) == 0.5f && TerrainMeshes::start_ms_for(-1.0f) == 0.5f &&
                TerrainMeshes::start_ms_for(std::numeric_limits<float>::quiet_NaN()) == 0.5f);
}

GIANT_TEST("terrain meshes: a tile changed while it builds is drawn with its newest heights") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    Terrain t;
    t.set_samples(8);
    t.set({0, 0}, Terrain::Heights(64, 0.0f));
    TerrainMeshes m(renderer.get());
    m.finish(t);
    const render::MeshId first = m.mesh({0, 0});
    GIANT_CHECK(first != render::k_no_mesh);
    t.modify({0, 0})->at(9) = 5.0f;
    m.update(t); // builds with 5
    t.modify({0, 0})->at(9) = 7.0f;
    m.finish(t);
    const geometry::ClusterMesh* drawn = renderer->mesh(m.mesh({0, 0}));
    GIANT_CHECK(drawn != nullptr);
    float highest = 0.0f;
    for (const geometry::Vertex& v : drawn->vertices) highest = std::max(highest, v.position.y);
    GIANT_CHECK(highest == 7.0f);
    // Old meshes are removed, and their ids reused: rebuilding does not grow the renderer's table.
    for (int k = 0; k < 20; ++k) {
        t.modify({0, 0})->at(9) = static_cast<float>(k);
        m.finish(t);
    }
    GIANT_CHECK(m.mesh({0, 0}) <= first + 2);
}

GIANT_TEST("terrain: tiles draw in their cells, as meshes at every distance") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    TerrainMeshes terrain(renderer.get());
    world::Scene scene;
    SceneFrame frame;
    scene.terrain.set_samples(8);
    scene.terrain.set({0, 0}, Terrain::Heights(64, 2.0f));
    scene.terrain.set({1, 0}, Terrain::Heights(64, 2.0f));
    world::Entity rock;
    rock.transform.position = {10.0, 2.0, 10.0};
    scene.add(rock);
    const auto build = [&] {
        terrain.update(scene.terrain);
        scene_frame(scene, *renderer, meshes, frame, &terrain);
    };
    const auto live = [&] {
        std::vector<render::Instance> out;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh != render::k_no_mesh) out.push_back(i);
        }
        return out;
    };
    build(); // meshes not built yet: only the rock
    GIANT_CHECK(live().size() == 1 && !live()[0].always_mesh);
    terrain.finish(scene.terrain);
    scene_frame(scene, *renderer, meshes, frame, &terrain);
    std::vector<render::Instance> now = live();
    GIANT_CHECK(now.size() == 3);
    usize ground = 0;
    for (const render::Instance& i : now) {
        if (!i.always_mesh) continue;
        ++ground;
        GIANT_CHECK(i.mesh == terrain.mesh(world::cell_of(i.position)) && i.position.y == 0.0);
        GIANT_CHECK(frame.materials[i.material].base_color == scene.terrain.material.base_color);
    }
    GIANT_CHECK(ground == 2 && frame.cells_rebuilt == 2); // the rock's cell and the empty one
    // The ground comes first in its cell.
    for (const render::CellRange& r : frame.cells) {
        for (u32 k = 1; k < r.count; ++k) GIANT_CHECK(!frame.instances[r.first + k].always_mesh);
    }

    // Nothing changed: nothing rebuilt.
    build();
    GIANT_CHECK(frame.cells_rebuilt == 0);
    // A new look: only the cells with ground, and in them only the ground
    // (in place: the rock is as it was, and the renderer is told so).
    const std::vector<render::CellRange> cells_before = frame.cells;
    const std::vector<render::Instance> list_before = frame.instances;
    scene.terrain.material.base_color = {0.5f, 0.1f, 0.1f};
    build();
    GIANT_CHECK(frame.cells_rebuilt == 2);
    for (const render::Instance& i : live()) {
        if (i.always_mesh) GIANT_CHECK(frame.materials[i.material].base_color == scene.terrain.material.base_color);
    }
    GIANT_CHECK(frame.cells.size() == cells_before.size() && frame.instances.size() == list_before.size());
    for (usize k = 0; k < frame.cells.size(); ++k) {
        const render::CellRange& r = frame.cells[k];
        GIANT_CHECK(r.first == cells_before[k].first && r.count == cells_before[k].count);
        if (r.version == cells_before[k].version) continue; // a hole
        GIANT_CHECK(r.prev_version == cells_before[k].version && r.changed_first == 0 && r.changed_count == 1);
        for (u32 j = 1; j < r.count; ++j) {
            const render::Instance& a = frame.instances[r.first + j];
            const render::Instance& b = list_before[r.first + j];
            GIANT_CHECK(a.position == b.position && a.mesh == b.mesh && a.material == b.material);
        }
    }
    // Layers: the ground's material turns terrain (shaded from the frame's
    // layers), the layers go to the renderer as given, and the plain
    // colour stays for the far voxel world. Without layers the ground goes through the terrain pass as one
    // layer of its plain look (what creeps up the foot of things reads the ground's look from the pass).
    GIANT_CHECK(frame.terrain_layers.size() == 1 && frame.terrain_layers[0].base_color == scene.terrain.material.base_color &&
                frame.terrain_layers[0].roughness == scene.terrain.material.roughness);
    for (const render::Instance& i : live()) GIANT_CHECK(frame.materials[i.material].terrain == i.always_mesh);
    world::TerrainLayer grass;
    grass.base_color = {0.1f, 0.3f, 0.05f};
    world::TerrainLayer cliff;
    cliff.min_slope = 35.0f;
    cliff.tiling = 8.0f;
    cliff.far_tiling = 3.0f;
    scene.terrain.material.layers = {grass, cliff};
    build();
    GIANT_CHECK(frame.cells_rebuilt == 0 && frame.terrain_layers.size() == 2); // (its material was terrain already)
    GIANT_CHECK(frame.terrain_layers[0].base_color == grass.base_color && frame.terrain_layers[1].min_slope == 35.0f &&
                frame.terrain_layers[1].tiling == 8.0f);
    // Far tiling goes as given; no relief, so from wherever the renderer's rule says.
    GIANT_CHECK(frame.terrain_layers[0].far_tiling == 5.0f && frame.terrain_layers[1].far_tiling == 3.0f &&
                frame.terrain_layers[1].far_from == 0.0f);
    GIANT_CHECK(frame.terrain_layers[0].base_color_texture == render::k_no_texture); // no images (and no library)
    // Patches go as the layer has them, and not without far tiling.
    GIANT_CHECK(frame.terrain_layers[0].patches && frame.terrain_layers[1].patches);
    scene.terrain.material.layers[0].patches = false;
    scene.terrain.material.layers[1].far_tiling = 1.0f;
    build();
    GIANT_CHECK(!frame.terrain_layers[0].patches && !frame.terrain_layers[1].patches);
    scene.terrain.material.layers = {grass, cliff};
    build();
    for (const render::Instance& i : live()) {
        GIANT_CHECK(frame.materials[i.material].terrain == i.always_mesh); // the rock is not ground
        if (i.always_mesh) GIANT_CHECK(frame.materials[i.material].base_color == scene.terrain.material.base_color);
    }
    // A layer's values change: the renderer gets them, no cell is rebuilt.
    scene.terrain.material.layers[1].min_slope = 40.0f;
    build();
    GIANT_CHECK(frame.cells_rebuilt == 0 && frame.terrain_layers[1].min_slope == 40.0f);
    scene.terrain.material.layers.clear();
    build();
    GIANT_CHECK(frame.cells_rebuilt == 0 && frame.terrain_layers.size() == 1);
    for (const render::Instance& i : live()) GIANT_CHECK(frame.materials[i.material].terrain == i.always_mesh);
    // Dense grass on plain ground: still the one layer of its plain look (also for the far grass past the
    // blades); the grass gone, the same.
    world::ScatterLayer meadow;
    meadow.name = "meadow";
    meadow.dense = true;
    meadow.items = {world::ScatterItem{}};
    scene.scatter.push_back(meadow);
    build();
    GIANT_CHECK(frame.cells_rebuilt == 0 && frame.terrain_layers.size() == 1);
    GIANT_CHECK(frame.terrain_layers[0].base_color == scene.terrain.material.base_color &&
                frame.terrain_layers[0].roughness == scene.terrain.material.roughness);
    for (const render::Instance& i : live()) GIANT_CHECK(frame.materials[i.material].terrain == i.always_mesh);
    scene.scatter[0].visible = false;
    build();
    GIANT_CHECK(frame.cells_rebuilt == 0 && frame.terrain_layers.size() == 1);
    for (const render::Instance& i : live()) GIANT_CHECK(frame.materials[i.material].terrain == i.always_mesh);
    scene.scatter.clear();
    build();
    // A tile goes: its cell (with no entities) goes once the mesh is dropped.
    scene.terrain.remove({1, 0});
    terrain.finish(scene.terrain);
    scene_frame(scene, *renderer, meshes, frame, &terrain);
    now = live();
    GIANT_CHECK(now.size() == 2);
    GIANT_CHECK(std::count_if(now.begin(), now.end(), [](const render::Instance& i) { return i.always_mesh; }) == 1);
    // A new scene: its tiles from scratch.
    world::Scene copy = scene;
    terrain.finish(copy.terrain);
    scene_frame(copy, *renderer, meshes, frame, &terrain);
    GIANT_CHECK(live().size() == 2);
}

GIANT_TEST("terrain commands: create, shape, sample, remove, all undoable") {
    Fixture f;
    // A 100 m square from (-10, -10): cells -1 to 1 on both axes.
    ai::CommandResult r = f.run("create_terrain", {{"from", {-10, -10}}, {"to", {90, 90}}, {"height", 5}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 9 && r.value["first_cell"] == Json::array({-1, -1}));
    GIANT_CHECK(r.value["heights"]["lowest"] == 5.0 && r.value["heights"]["highest"] == 5.0);
    // An edge on a cell border does not reach into the next cell.
    r = f.run("create_terrain", {{"from", {0, 0}}, {"to", {64, 128}}, {"hills", {{"amplitude", 10}, {"seed", 3}}}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 2 && r.value["terrain_tiles"] == 9); // (0, 0) and (0, 1): already there
    const float low = r.value["heights"]["lowest"].get<float>();
    const float high = r.value["heights"]["highest"].get<float>();
    GIANT_CHECK(low >= -10.0f && high <= 10.0f && high > low);

    r = f.run("get_terrain", {{"points", {{32, 32}, {-5, -5}, {500, 500}}}, {"cell", {-1, -1}}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 9 && r.value["samples"] == 64 && r.value["spacing"] == 1.0);
    GIANT_CHECK(r.value["heights"][1] == 5.0 && r.value["heights"][2].is_null());
    GIANT_CHECK(std::fabs(r.value["heights"][0].get<double>() - *f.state.scene.terrain.height_at(32, 32)) < 1e-9);
    GIANT_CHECK(r.value["cell_heights"].size() == 4096 && r.value["meshes"]["building"] == 9);
    GIANT_CHECK(r.value["first_cell"] == Json::array({-1, -1}) && r.value["last_cell"] == Json::array({1, 1}));

    // The spacing changes only with no terrain.
    r = f.run("create_terrain", {{"from", {0, 0}}, {"to", {1, 1}}, {"samples", 16}});
    GIANT_CHECK(!r.ok && r.error.find("only while there is no terrain") != std::string::npos);
    GIANT_CHECK(!f.run("create_terrain", {{"from", {0, 0}}, {"to", {1, 1}}, {"samples", 48}}).ok); // schema
    GIANT_CHECK(!f.run("create_terrain", {{"from", {0, 0}}, {"to", {5000, 5000}}}).ok);           // too many

    // One tile by hand.
    Json heights = Json::array();
    for (int i = 0; i < 4096; ++i) heights.push_back(i % 64 == 0 ? 3.0 : 1.0);
    r = f.run("set_terrain_heights", {{"cell", {7, 7}}, {"heights", heights}});
    GIANT_CHECK(r.ok && r.value["terrain_tiles"] == 10 && r.value["heights"]["highest"] == 3.0);
    GIANT_CHECK(!f.run("set_terrain_heights", {{"cell", {7, 7}}, {"heights", Json::array({1, 2, 3})}}).ok);
    r = f.run("set_terrain_heights", {{"cell", {7, 7}}, {"heights", Json(std::vector<float>(64, 1.0f))}});
    GIANT_CHECK(!r.ok && r.error.find("must hold 4096") != std::string::npos);

    r = f.run("set_terrain_material", {{"base_color", {0.1, 0.4, 0.1}}, {"roughness", 0.7}});
    GIANT_CHECK(r.ok && f.state.scene.terrain.material.roughness == 0.7f);

    // Undo walks it all back.
    GIANT_CHECK(f.commands.undo()); // material
    GIANT_CHECK(f.state.scene.terrain.material == world::TerrainMaterial{});
    GIANT_CHECK(f.commands.undo()); // the hand-made tile
    GIANT_CHECK(f.state.scene.terrain.size() == 9 && f.state.scene.terrain.find({7, 7}) == nullptr);
    GIANT_CHECK(f.commands.undo()); // the hills: those two tiles flat again
    GIANT_CHECK(*f.state.scene.terrain.height_at(32, 32) == 5.0 && f.state.scene.terrain.size() == 9);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(*f.state.scene.terrain.height_at(32, 32) != 5.0 && f.state.scene.terrain.size() == 9);

    // Removing: an area, then everything; undo brings them back.
    r = f.run("remove_terrain", {{"from", {-64, -64}}, {"to", {-1, -1}}});
    GIANT_CHECK(r.ok && r.value["removed"] == 1 && r.value["terrain_tiles"] == 8);
    r = f.run("remove_terrain", {{"all", true}});
    GIANT_CHECK(r.ok && r.value["removed"] == 8 && f.state.scene.terrain.empty());
    GIANT_CHECK(!f.run("remove_terrain").ok);
    // With none left, the spacing may change (and undo puts both back).
    r = f.run("create_terrain", {{"from", {0, 0}}, {"to", {10, 10}}, {"samples", 16}});
    GIANT_CHECK(r.ok && f.state.scene.terrain.samples() == 16 && r.value["spacing"] == 4.0);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.terrain.empty() && f.state.scene.terrain.samples() == 64);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.terrain.size() == 8);
    GIANT_CHECK(f.commands.redo() && f.commands.redo());
    GIANT_CHECK(f.state.scene.terrain.samples() == 16 && f.state.scene.terrain.size() == 1);
}

GIANT_TEST("terrain commands: layers set as a whole, read back, undone, and their images checked") {
    Fixture f;
    ai::CommandResult r = f.run("set_terrain_layers",
                                {{"layers", Json::array({Json{{"base_color", {0.1, 0.3, 0.05}}},
                                                         Json{{"min_slope", 35}, {"tiling", 8}, {"far_tiling", 3}, {"roughness", 0.8}},
                                                         Json{{"min_height", 1500}, {"height_blend", 50}, {"patches", false}}})}});
    GIANT_CHECK(r.ok && r.value["layers"].size() == 3);
    const std::vector<world::TerrainLayer>& layers = f.state.scene.terrain.material.layers;
    GIANT_CHECK(layers.size() == 3 && layers[0].base_color == (Vec3{0.1f, 0.3f, 0.05f}) && layers[1].min_slope == 35.0f &&
                layers[1].tiling == 8.0f && layers[1].roughness == 0.8f && layers[2].min_height == 1500.0f &&
                layers[2].height_blend == 50.0f && layers[2].max_slope == 90.0f); // left out: the defaults
    r = f.run("get_terrain");
    GIANT_CHECK(r.ok && r.value["material"]["layers"].size() == 3 && r.value["material"]["layers"][1]["min_slope"] == 35.0);
    // Far tiling: as given, or 5 times; 1 is off.
    GIANT_CHECK(layers[1].far_tiling == 3.0f && layers[0].far_tiling == 5.0f &&
                r.value["material"]["layers"][1]["far_tiling"] == 3.0 && r.value["material"]["layers"][0]["far_tiling"] == 5.0);
    // Patches: on unless told (snow with its wind ripples has them off), read back, kept by a save.
    GIANT_CHECK(layers[0].patches && !layers[2].patches && r.value["material"]["layers"][0]["patches"] == true &&
                r.value["material"]["layers"][2]["patches"] == false);
    {
        world::Scene again;
        GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), again));
        GIANT_CHECK(again.terrain.material.layers.size() == 3 && again.terrain.material.layers[0].patches &&
                    !again.terrain.material.layers[2].patches);
    }
    // The plain look keeps the layers.
    GIANT_CHECK(f.run("set_terrain_material", {{"roughness", 0.5}}).ok && layers.size() == 3);
    GIANT_CHECK(f.commands.undo());
    // Mud: automatic (null) unless told.
    r = f.run("set_terrain_layers", {{"layers", Json::array({Json{{"mud", 0.4}}, Json{{"mud", nullptr}}, Json::object()})}});
    GIANT_CHECK(r.ok && layers.size() == 3 && layers[0].mud == 0.4f && layers[1].mud < 0.0f && layers[2].mud < 0.0f);
    r = f.run("get_terrain");
    GIANT_CHECK(r.ok && std::abs(r.value["material"]["layers"][0]["mud"].get<float>() - 0.4f) < 1e-6f &&
                r.value["material"]["layers"][1]["mud"].is_null());
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"mud", 1.5}}})}}).ok);
    GIANT_CHECK(f.commands.undo());
    // Out of range, too many, an image that is not there, a metal image: refused, nothing changed.
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"max_slope", 95}}})}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"tiling", 0}}})}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"far_tiling", 0.5}}})}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"far_tiling", 16.5}}})}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json(std::vector<Json>(9, Json::object()))}}).ok);
    r = f.run("set_terrain_layers",
              {{"layers", Json::array({Json::object(), Json{{"maps", {{"base_color", "no/such/grass.png"}}}}})}});
    GIANT_CHECK(!r.ok && r.error.find("layers[1].maps.base_color") != std::string::npos);
    r = f.run("set_terrain_layers", {{"layers", Json::array({Json{{"maps", {{"occlusion", "no/such/ao.png"}}}}})}});
    GIANT_CHECK(!r.ok && r.error.find("maps.occlusion") != std::string::npos);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"maps", {{"metallic", "x.png"}}}}})}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"maps", {{"opacity", "x.png"}}}}})}}).ok);
    GIANT_CHECK(layers.size() == 3);
    GIANT_CHECK(f.run("set_terrain_layers", {{"layers", Json::array({Json{{"tiling", 0.05}}})}}).ok); // the least
    GIANT_CHECK(f.commands.undo() && layers.size() == 3);
    // An image a layer names already goes back as it is, even with its file
    // gone (read back, one value changed, sent again).
    f.state.scene.terrain.material.layers[0].maps.base_color = "gone/grass.png";
    // (A scan's separate roughness and occlusion images too: read back and taken again.)
    f.state.scene.terrain.material.layers[0].maps.roughness = "gone/grass_roughness.jpg";
    f.state.scene.terrain.material.layers[0].maps.occlusion = "gone/grass_ao.jpg";
    Json back = f.run("get_terrain").value["material"]["layers"];
    GIANT_CHECK(back[0]["maps"]["roughness"] == "gone/grass_roughness.jpg" && back[0]["maps"]["occlusion"] == "gone/grass_ao.jpg");
    back[1]["roughness"] = 0.3;
    r = f.run("set_terrain_layers", {{"layers", back}});
    GIANT_CHECK(r.ok && layers[0].maps.base_color == "gone/grass.png" && layers[1].roughness == 0.3f &&
                layers[0].maps.roughness == "gone/grass_roughness.jpg" && layers[0].maps.occlusion == "gone/grass_ao.jpg");
    GIANT_CHECK(f.commands.undo());
    // None again, then undo, then redo.
    GIANT_CHECK(f.run("set_terrain_layers", {{"layers", Json::array()}}).ok && layers.empty());
    GIANT_CHECK(f.commands.undo() && layers.size() == 3);
    GIANT_CHECK(f.commands.undo() && layers.empty());
    GIANT_CHECK(f.commands.redo() && layers.size() == 3);
}

GIANT_TEST("ground scans: lengths, a json's sizes and which file is which channel") {
    GIANT_CHECK(scan_metres("2x2 m") == 2.0f && scan_metres("1x1") == 1.0f && scan_metres("0.042 m") == 0.042f);
    GIANT_CHECK(scan_metres("9.2 cm") == 0.092f && scan_metres("92mm") == 0.092f && scan_metres(" 4 ") == 4.0f);
    GIANT_CHECK(scan_metres("2 x 1.5 m") == 2.0f && scan_metres("3 metres") == 3.0f && scan_metres("2X2M") == 2.0f);
    // Nothing, no number, a unit not known, more words after: not a length (not a guess).
    GIANT_CHECK(scan_metres("") == 0.0f && scan_metres("wide") == 0.0f && scan_metres("0 m") == 0.0f &&
                scan_metres("1.2.3") == 0.0f && scan_metres("2x2 m (symmetric)") == 0.0f && scan_metres("0.5 ft") == 0.0f &&
                scan_metres("20 in") == 0.0f && scan_metres("4096 px/m") == 0.0f && scan_metres("2x m") == 0.0f &&
                scan_metres("1e3") == 0.0f && scan_metres("2,5 m") == 0.0f);
    GIANT_CHECK(scan_metres("99999999999999999999999999999999999999999999 km") == 1e9f);
    // The list of facts scans carry; the area before the physical size, either alone.
    ScanSizes sizes = scan_sizes(R"({"meta": [{"key": "scanArea", "name": "Scan Area", "value": "2x2 m"},
        {"key": "height", "value": "0.092 m"}, {"key": "tileable", "value": true},
        {"key": "texelDensity", "value": "4096 px/m"}, {"key": "physicalSize", "value": "1x1"}]})");
    GIANT_CHECK(sizes.tiling == 2.0f && sizes.relief == 0.092f);
    sizes = scan_sizes(R"({"meta": [{"key": "physicalSize", "value": "1x1"}, {"key": "height", "value": "0.042 m"}]})");
    GIANT_CHECK(sizes.tiling == 1.0f && sizes.relief == 0.042f);
    // Said only at the top, or only with each image; numbers as well as text.
    GIANT_CHECK(scan_sizes(R"({"physicalSize": "4x4", "meta": []})").tiling == 4.0f);
    GIANT_CHECK(scan_sizes(R"({"physicalSize": null, "maps": [{"type": "albedo"}, 3, {"physicalSize": "0.5x0.5"}]})").tiling == 0.5f);
    // Said twice, once empty: the one that says something. A number past any float: held, not infinite.
    GIANT_CHECK(scan_sizes(R"({"meta": [{"key": "scanArea", "value": "2x2 m"}, {"key": "scanArea", "value": ""}]})").tiling == 2.0f);
    GIANT_CHECK(scan_sizes(R"({"meta": [{"key": "height", "value": 1e300}, {"key": "scanArea", "value": 1e300}]})").relief ==
                world::k_max_terrain_relief);
    GIANT_CHECK(scan_sizes(R"({"meta": [{"key": "height", "value": 0.2}]})").relief == 0.2f);
    // Out of what a layer takes: held to it. Not json, not an object, facts of the wrong kind: nothing.
    sizes = scan_sizes(R"({"meta": [{"key": "scanArea", "value": "5000 m"}, {"key": "height", "value": "30 m"}]})");
    GIANT_CHECK(sizes.tiling == world::k_max_terrain_tiling && sizes.relief == world::k_max_terrain_relief);
    for (const char* bad : {"", "{", "[1, 2]", R"({"meta": 3})", R"({"meta": [3, {"key": 1}, {"key": "height"}]})",
                            R"({"meta": [{"key": "scanArea", "value": [2, 2]}, {"key": "height", "value": -1}]})"}) {
        sizes = scan_sizes(bad);
        GIANT_CHECK(sizes.tiling == 0.0f && sizes.relief == 0.0f);
    }

    // A set as a scan library unpacks it: the channel is the name's last word; the rest are left.
    GroundScan scan = sort_scan_files({"s/uk4_4K_AO.jpg", "s/uk4_4K_Basecolor.jpg", "s/uk4_4K_Bump.jpg", "s/uk4_4K_Cavity.jpg",
                                       "s/uk4_4K_Displacement.jpg", "s/uk4_4K_Gloss.jpg", "s/uk4_4K_Normal.jpg",
                                       "s/uk4_4K_Roughness.jpg", "s/uk4_4K_Specular.jpg", "s/uk4.json", "s/uk4_Preview.png"});
    GIANT_CHECK(scan.maps.base_color == "s/uk4_4K_Basecolor.jpg" && scan.maps.normal == "s/uk4_4K_Normal.jpg" &&
                scan.maps.roughness == "s/uk4_4K_Roughness.jpg" && scan.maps.occlusion == "s/uk4_4K_AO.jpg" &&
                scan.relief_map == "s/uk4_4K_Displacement.jpg" && !scan.maps.normal_green_down && scan.notes.empty());
    // A surface whose own name holds a channel's word; the sharpest copy, the whole image before a coarser one;
    // a height image the editor does not read is said, not taken.
    scan = sort_scan_files({"Rough_Rock_Color_2K_Normal_LOD2.png", "Rough_Rock_Color_2K_Normal.png", "Rough_Rock_Color_8K_Normal_LOD1.png",
                            "Rough_Rock_Color_2K_Albedo.png", "Rough_Rock_Color_4K_Albedo.png", "Rough_Rock_Color_4K_Displacement.exr"});
    GIANT_CHECK(scan.maps.base_color == "Rough_Rock_Color_4K_Albedo.png" && scan.maps.normal == "Rough_Rock_Color_2K_Normal.png" &&
                scan.maps.roughness.empty() && scan.relief_map.empty() && scan.notes.size() == 3 &&
                scan.notes.back().find("format") != std::string::npos);
    // Other libraries' names; a normal map made for DirectX says so.
    scan = sort_scan_files({"gravel_diff_4k.jpg", "gravel_nor_dx_4k.jpg", "gravel_rough_4k.jpg", "gravel_ao_4k.jpg", "gravel_disp_4k.png"});
    GIANT_CHECK(scan.maps.base_color == "gravel_diff_4k.jpg" && scan.maps.normal == "gravel_nor_dx_4k.jpg" &&
                scan.maps.normal_green_down && scan.maps.roughness == "gravel_rough_4k.jpg" &&
                scan.maps.occlusion == "gravel_ao_4k.jpg" && scan.relief_map == "gravel_disp_4k.png");
    scan = sort_scan_files({"gravel_nor_gl_4k.jpg", "gravel_diff_4k.jpg"});
    GIANT_CHECK(scan.maps.normal == "gravel_nor_gl_4k.jpg" && !scan.maps.normal_green_down);
    // Kept both ways: the one with green up. Sizes as plain numbers; a number in the surface's name; "lodge" is no level.
    scan = sort_scan_files({"t/Ground037_4K-JPG_Color.jpg", "t/Ground037_4K-JPG_NormalDX.jpg", "t/Ground037_4K-JPG_NormalGL.jpg",
                            "t/Ground037_4K-JPG_AmbientOcclusion.jpg", "t/Ground037_4K-JPG_Roughness.jpg", "t/Ground037_4K-JPG_Displacement.tga"});
    GIANT_CHECK(scan.maps.base_color == "t/Ground037_4K-JPG_Color.jpg" && scan.maps.normal == "t/Ground037_4K-JPG_NormalGL.jpg" &&
                !scan.maps.normal_green_down && scan.maps.occlusion == "t/Ground037_4K-JPG_AmbientOcclusion.jpg" &&
                scan.relief_map == "t/Ground037_4K-JPG_Displacement.tga" && scan.notes.empty());
    scan = sort_scan_files({"lodge_floor_Albedo_2048.png", "lodge_floor_Albedo_4096x4096.png", "lodge_floor_Albedo_1024.png",
                            "lodge_floor_Normal_2048x2048.png", "lodge_floor_ORM_2048.png", "lodge_floor_Roughness_2048.png"});
    GIANT_CHECK(scan.maps.base_color == "lodge_floor_Albedo_4096x4096.png" && scan.maps.normal == "lodge_floor_Normal_2048x2048.png" &&
                scan.maps.roughness_metal == "lodge_floor_ORM_2048.png" && scan.maps.roughness.empty());
    // Hidden files and what unpacking on another system leaves are no images of the scan.
    scan = sort_scan_files({"s/._ygc_4K_Basecolor.jpg", "s/ygc_4K_Basecolor.jpg", "s/__MACOSX/._ygc_4K_Normal.jpg", "s/ygc_4K_Normal.jpg"});
    GIANT_CHECK(scan.maps.base_color == "s/ygc_4K_Basecolor.jpg" && scan.maps.normal == "s/ygc_4K_Normal.jpg" && !scan.several);
    // A folder of several scans: no layer is mixed from them. One scan with its images a folder down: its own only.
    scan = sort_scan_files({"fab/cave/a_4K_Basecolor.jpg", "fab/cave/a_4K_Normal.jpg", "fab/snow/b_4K_Basecolor.jpg",
                            "fab/snow/b_4K_Roughness.jpg", "fab/snow/b_8K_Displacement.jpg"});
    GIANT_CHECK(scan.several && scan.maps.empty() && scan.relief_map.empty());
    scan = sort_scan_files({"rock/textures/r_Albedo.png", "rock/previews/r_Normal.png", "rock/r_Roughness.png", "rock/textures/r_AO.png"});
    GIANT_CHECK(!scan.several && scan.maps.base_color == "rock/textures/r_Albedo.png" && scan.maps.normal.empty() &&
                scan.maps.roughness.empty() && scan.maps.occlusion == "rock/textures/r_AO.png");
    // The colour image in a format the editor does not read: said so.
    scan = sort_scan_files({"e/rock_diff_4k.exr", "e/rock_nor_gl_4k.exr"});
    GIANT_CHECK(scan.maps.base_color.empty() && scan.colour_unread && scan.notes.front().find("format") != std::string::npos);
}

GIANT_TEST("terrain commands: a layer from a scan's folder lies at the scan's own size") {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("giant_scan_test_" + std::to_string(std::random_device{}()));
    fs::remove_all(root);
    fs::create_directories(root / "gravel" / "textures");
    fs::create_directories(root / "bare");
    fs::create_directories(root / "none");
    const auto write = [](const fs::path& path, const char* text) { std::ofstream(path, std::ios::binary) << text; };
    for (const char* name : {"uk4_4K_AO.jpg", "uk4_4K_Basecolor.jpg", "uk4_4K_Displacement.jpg", "uk4_4K_Normal.jpg",
                             "uk4_4K_Roughness.jpg", "uk4_4K_Gloss.jpg"}) {
        write(root / "gravel" / "textures" / name, "x");
    }
    write(root / "gravel" / "uk4.json",
          R"({"id": "uk4", "meta": [{"key": "scanArea", "value": "2x2"}, {"key": "height", "value": "0.092 m"}]})");
    write(root / "gravel" / "other.json", "not json");
    write(root / "gravel" / "textures" / ".uk4_4K_Basecolor.jpg", "x"); // (a hidden copy: not the scan's)
    // Too deep to be looked at (and never counted): three folders down.
    fs::create_directories(root / "gravel" / "a" / "b" / "c");
    write(root / "gravel" / "a" / "b" / "c" / "deep_Basecolor.jpg", "x");
    // A folder of two scans; one whose json lies beside the other's images, not its own.
    fs::create_directories(root / "both" / "one");
    fs::create_directories(root / "both" / "two");
    write(root / "both" / "one" / "one_Albedo.png", "x");
    write(root / "both" / "two" / "two_Albedo.png", "x");
    write(root / "both" / "two" / "two_Height.png", "x");
    write(root / "both" / "one" / "one.json", R"({"meta": [{"key": "scanArea", "value": "7x7"}, {"key": "height", "value": "1 m"}]})");
    write(root / "both" / "sizes.json", R"({"meta": [{"key": "scanArea", "value": "3x3"}]})");
    write(root / "bare" / "soil_Albedo.png", "x");
    write(root / "bare" / "soil_Height.png", "x");
    write(root / "none" / "readme.txt", "x");
    const std::string gravel = path_to_utf8(root / "gravel");

    Fixture f;
    const std::vector<world::TerrainLayer>& layers = f.state.scene.terrain.material.layers;
    // No layers yet: the scan becomes the first, at its own size and height.
    ai::CommandResult r = f.run("set_terrain_layer_scan", Json{{"folder", gravel}});
    GIANT_CHECK(r.ok && layers.size() == 1 && layers[0].tiling == 2.0f && layers[0].relief == 0.092f);
    GIANT_CHECK(layers[0].maps.base_color.ends_with("gravel/textures/uk4_4K_Basecolor.jpg") &&
                layers[0].maps.normal.ends_with("uk4_4K_Normal.jpg") && layers[0].maps.roughness.ends_with("uk4_4K_Roughness.jpg") &&
                layers[0].maps.occlusion.ends_with("uk4_4K_AO.jpg") && layers[0].relief_map.ends_with("uk4_4K_Displacement.jpg") &&
                layers[0].base_color == (Vec3{1.0f, 1.0f, 1.0f}) && layers[0].roughness == 1.0f);
    GIANT_CHECK(r.value["scan"]["tiling_from"] == "scan" && r.value["scan"]["relief_from"] == "scan" &&
                r.value["scan"]["added"] == true && r.value["scan"]["layer"] == 0 && r.value["scan"]["notes"].empty() &&
                r.value["scan"]["described_by"].get<std::string>().ends_with("gravel/uk4.json") && r.value["layers"].size() == 1);
    // What it found goes back through set_terrain_layers as it is.
    GIANT_CHECK(f.run("set_terrain_layers", {{"layers", f.run("get_terrain").value["material"]["layers"]}}).ok);
    GIANT_CHECK(f.commands.undo());
    // A second layer with its bands; the scan put on it keeps where it lies, its far tiling and patches.
    Json list = f.run("get_terrain").value["material"]["layers"];
    list.push_back(Json{{"min_slope", 35}, {"far_tiling", 3}, {"patches", false}, {"tiling", 8}, {"roughness", 0.4}});
    GIANT_CHECK(f.run("set_terrain_layers", {{"layers", list}}).ok && layers.size() == 2);
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "bare")}, {"layer", 1}});
    GIANT_CHECK(r.ok && layers.size() == 2 && layers[1].min_slope == 35.0f && layers[1].far_tiling == 3.0f && !layers[1].patches);
    // No json: the size it had is kept, no relief without a height said, and the notes say what was missing.
    GIANT_CHECK(layers[1].tiling == 8.0f && layers[1].relief == 0.0f && layers[1].relief_map.ends_with("soil_Height.png") &&
                layers[1].maps.normal.empty() && layers[1].roughness == 0.4f && r.value["scan"]["tiling_from"] == "kept" &&
                r.value["scan"]["relief_from"] == "none" && r.value["scan"]["notes"].size() == 5 && r.value["scan"]["described_by"] == "");
    // A layer that stood high under one scan does not keep that height under another's image; its plain
    // roughness, which stood at 1 under a roughness image, goes back to the plain default without one.
    GIANT_CHECK(f.run("set_terrain_layer_scan", Json{{"folder", gravel + "/"}, {"layer", 1}}).ok && layers[1].relief == 0.092f &&
                layers[1].roughness == 1.0f && layers[1].min_slope == 35.0f);
    r = f.run("set_terrain_layer_scan", Json{{"folder", "  \"" + path_to_utf8(root / "bare") + "\" "}, {"layer", 1}});
    GIANT_CHECK(r.ok && layers[1].relief == 0.0f && layers[1].relief_map.ends_with("soil_Height.png") &&
                layers[1].roughness == world::TerrainLayer{}.roughness && layers[1].maps.roughness.empty() &&
                layers[1].maps.occlusion.empty() && r.value["scan"]["relief_from"] == "none");
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && layers[1].relief_map.ends_with("soil_Height.png") && layers[1].roughness == 0.4f);
    // A scan's own folder inside a folder of scans: its images only, the size from the json above them,
    // never from the other scan's. The folder of both: refused.
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "both" / "two")}, {"layer", 1}, {"relief", 0.1}});
    GIANT_CHECK(r.ok && layers[1].relief == 0.1f && r.value["scan"]["tiling_from"] == "kept");
    GIANT_CHECK(f.commands.undo());
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "both")}});
    GIANT_CHECK(!r.ok && r.error.find("several scans") != std::string::npos);
    // A relief asked for where there is no height image: said, not set.
    fs::remove(root / "bare" / "soil_Height.png");
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "bare")}, {"layer", 1}, {"relief", 0.3}});
    GIANT_CHECK(r.ok && layers[1].relief == 0.0f && layers[1].relief_map.empty() &&
                r.value["scan"]["notes"].back().get<std::string>().find("no height image") != std::string::npos);
    GIANT_CHECK(f.commands.undo());
    write(root / "bare" / "soil_Height.png", "x");
    // Sizes given win over the scan's; a new layer by the count of layers.
    r = f.run("set_terrain_layer_scan", Json{{"folder", gravel}, {"layer", 2}, {"tiling", 3}, {"relief", 0.2}, {"normal_green_down", true}});
    GIANT_CHECK(r.ok && layers.size() == 3 && layers[2].tiling == 3.0f && layers[2].relief == 0.2f && layers[2].maps.normal_green_down &&
                r.value["scan"]["tiling_from"] == "given" && r.value["scan"]["relief_from"] == "given");
    // One undo each.
    GIANT_CHECK(f.commands.undo() && layers.size() == 2 && f.commands.undo() && layers[1].maps.base_color.empty() &&
                layers[1].roughness == 0.4f);
    GIANT_CHECK(f.commands.redo() && layers[1].maps.base_color.ends_with("soil_Albedo.png"));
    // Refused, nothing changed: no such folder, no colour image, a layer past the end, out of range, all eight taken.
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "nowhere")}});
    GIANT_CHECK(!r.ok && r.error.find("no such folder") != std::string::npos);
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "none")}});
    GIANT_CHECK(!r.ok && r.error.find("no colour image") != std::string::npos);
    GIANT_CHECK(!f.run("set_terrain_layer_scan", Json{{"folder", gravel}, {"layer", 5}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layer_scan", Json{{"folder", gravel}, {"layer", 8}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layer_scan", Json{{"folder", gravel}, {"relief", 3}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layer_scan", Json{{"folder", ""}}).ok && !f.run("set_terrain_layer_scan", Json{{"folder", " \"\" "}}).ok);
    // A folder of thousands of files is no scan: given up on, not walked to its end.
    fs::create_directories(root / "heap");
    for (int i = 0; i < 4100; ++i) write(root / "heap" / ("f" + std::to_string(i) + ".txt"), "");
    r = f.run("set_terrain_layer_scan", Json{{"folder", path_to_utf8(root / "heap")}});
    GIANT_CHECK(!r.ok && r.error.find("too many files") != std::string::npos);
    GIANT_CHECK(layers.size() == 2);
    GIANT_CHECK(f.run("set_terrain_layers", {{"layers", Json(std::vector<Json>(8, Json::object()))}}).ok);
    r = f.run("set_terrain_layer_scan", Json{{"folder", gravel}});
    GIANT_CHECK(!r.ok && r.error.find("already") != std::string::npos && layers.size() == 8);
    GIANT_CHECK(f.run("set_terrain_layer_scan", Json{{"folder", gravel}, {"layer", 7}}).ok && layers[7].tiling == 2.0f);
    GIANT_CHECK(f.commands.undo() && layers.size() == 8 && layers[7].maps.empty());
    fs::remove_all(root);
}

GIANT_TEST("terrain commands: work a command and a terrain may hold is capped") {
    Fixture f;
    // 40 x 40 tiles of 128 samples: 26M heights, over the 16.7M a command may make.
    ai::CommandResult r = f.run("create_terrain", {{"from", {0, 0}}, {"to", {2560, 2560}}, {"samples", 128}});
    GIANT_CHECK(!r.ok && r.error.find("split it") != std::string::npos && f.state.scene.terrain.empty());
    GIANT_CHECK(f.state.scene.terrain.samples() == 64); // refused: nothing changed
    // Under it: fine, and made in parallel the same as one by one.
    r = f.run("create_terrain", {{"from", {0, 0}}, {"to", {639, 639}}, {"samples", 128},
                                 {"hills", {{"seed", 9}}}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 100);
    world::HillsSettings h;
    h.seed = 9;
    GIANT_CHECK(f.state.scene.terrain.find({7, 3})->at(5 * 128 + 77) ==
                world::hills_height(h, 7 * 64.0 + 77 * 0.5, 3 * 64.0 + 5 * 0.5));
}

GIANT_TEST("terrain commands: saved with the scene") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {100, 10}}, {"hills", Json::object()}}).ok);

    const std::filesystem::path file = std::filesystem::temp_directory_path() / "giant_terrain.scene.json";
    GIANT_CHECK(f.run("save_scene", {{"path", file.string()}}).ok);
    const world::Terrain made = f.state.scene.terrain;
    GIANT_CHECK(f.run("new_scene").ok && f.state.scene.terrain.empty());
    GIANT_CHECK(f.run("load_scene", {{"path", file.string()}}).ok);
    GIANT_CHECK(f.state.scene.terrain.size() == 2 && f.state.scene.terrain.tiles() == made.tiles());
    std::error_code e;
    std::filesystem::remove(file, e);
}

GIANT_TEST("terrain commands: a layer's relief is set, checked, read back and saved with the scene") {
    Fixture f;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_terrain_relief";
    std::filesystem::create_directories(dir);
    const std::string image = (dir / "rocks height.png").generic_string();
    std::ofstream(dir / "rocks height.png", std::ios::binary) << "png";
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {10, 10}}}).ok);
    ai::CommandResult r = f.run("set_terrain_layers", {{"layers", Json::array({Json{{"relief_map", image}, {"relief", 0.25}}})}});
    const std::vector<world::TerrainLayer>& layers = f.state.scene.terrain.material.layers;
    GIANT_CHECK(r.ok && layers.size() == 1 && layers[0].relief_map == image && layers[0].relief == 0.25f);
    GIANT_CHECK(r.value["layers"][0]["relief_map"] == image && r.value["layers"][0]["relief"].get<float>() == 0.25f);
    // Left out: none. A file that is not there, or a relief out of range: refused.
    GIANT_CHECK(world::TerrainLayer{}.relief == 0.0f && world::TerrainLayer{}.relief_map.empty());
    r = f.run("set_terrain_layers", {{"layers", Json::array({Json{{"relief_map", "no/such/height.png"}}})}});
    GIANT_CHECK(!r.ok && r.error.find("layers[0].relief_map") != std::string::npos);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"relief", 2.5}}})}}).ok);
    GIANT_CHECK(!f.run("set_terrain_layers", {{"layers", Json::array({Json{{"relief", -0.1}}})}}).ok);
    GIANT_CHECK(layers.size() == 1 && layers[0].relief == 0.25f);
    // Saved and loaded with the scene; and one named already goes back as it is with its file gone.
    const std::filesystem::path file = dir / "relief.scene.json";
    GIANT_CHECK(f.run("save_scene", {{"path", file.string()}}).ok);
    GIANT_CHECK(f.run("new_scene").ok && f.state.scene.terrain.material.layers.empty());
    GIANT_CHECK(f.run("load_scene", {{"path", file.string()}}).ok);
    const std::vector<world::TerrainLayer>& loaded = f.state.scene.terrain.material.layers;
    GIANT_CHECK(loaded.size() == 1 && loaded[0].relief_map == image && loaded[0].relief == 0.25f);
    std::error_code e;
    std::filesystem::remove(dir / "rocks height.png", e);
    Json back = f.run("get_terrain").value["material"]["layers"];
    back[0]["relief"] = 0.5;
    r = f.run("set_terrain_layers", {{"layers", back}});
    GIANT_CHECK(r.ok && f.state.scene.terrain.material.layers[0].relief == 0.5f &&
                f.state.scene.terrain.material.layers[0].relief_map == image);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.terrain.material.layers[0].relief == 0.25f);
    // Its settings (this machine's): only what is given changes; out of range is refused.
    GIANT_CHECK(!f.run("set_terrain_relief", {{"on", false}}).ok); // (no relief here: said)
    TerrainMeshes ground(nullptr);
    GroundRelief relief(nullptr, ground);
    f.state.ground_relief = &relief;
    r = f.run("set_terrain_relief", {{"detail", 4}});
    GIANT_CHECK(r.ok && relief.detail == 4 && relief.reach == 1 && relief.on && r.value["reach"] == 1 && r.value["on"] == true);
    r = f.run("set_terrain_relief", {{"on", false}, {"reach", 0}});
    GIANT_CHECK(r.ok && !relief.on && relief.reach == 0 && relief.detail == 4);
    GIANT_CHECK(!f.run("set_terrain_relief", {{"detail", 0}}).ok && !f.run("set_terrain_relief", {{"reach", 3}}).ok);
    GIANT_CHECK(!f.run("set_terrain_relief", {{"detail", 17}}).ok && relief.detail == 4);
    const Json told = f.run("get_terrain").value["relief"];
    GIANT_CHECK(told["on"] == false && told["detail"] == 4 && told["reach"] == 0);
    f.state.ground_relief = nullptr;
    std::filesystem::remove_all(dir, e);
}

GIANT_TEST("terrain meshes: another's mesh is drawn in a tile's place while set, and the tile counts as changed") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    Terrain t;
    t.set_samples(8);
    t.set({0, 0}, Terrain::Heights(64, 1.0f));
    TerrainMeshes m(renderer.get());
    // No mesh of its own yet: nothing is drawn there, whatever is set.
    m.draw_instead({0, 0}, 77);
    GIANT_CHECK(m.mesh({0, 0}) == render::k_no_mesh);
    for (u32 i = 0; i < 2000 && m.mesh({0, 0}) == render::k_no_mesh; ++i) {
        m.finish(t);
    }
    const render::MeshId own = [&] {
        m.draw_instead({0, 0}, render::k_no_mesh);
        return m.mesh({0, 0});
    }();
    GIANT_CHECK(own != render::k_no_mesh);
    m.take_changed();
    m.draw_instead({0, 0}, own + 1000);
    GIANT_CHECK(m.mesh({0, 0}) == own + 1000 && m.drawn({0, 0}));
    GIANT_CHECK((m.take_changed() == std::vector<CellCoord>{CellCoord{0, 0}}));
    m.draw_instead({0, 0}, render::k_no_mesh);
    GIANT_CHECK(m.mesh({0, 0}) == own && m.take_changed().size() == 1);
    m.draw_instead({0, 0}, render::k_no_mesh); // nothing set: nothing changed
    GIANT_CHECK(m.take_changed().empty());
}

GIANT_TEST("terrain commands: sculpt a stroke, undone in one step; a drag's calls are one step too") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 2}}).ok);
    ai::CommandResult r = f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{20, 30}, {100, 30}}},
                                                   {"radius", 6}, {"strength", 1}, {"falloff", 0}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 2 && r.value["dabs"].get<int>() > 50);
    const Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(t.height_at(60, 30).value() > 2.0 && t.height_at(60, 50).value() == 2.0);
    GIANT_CHECK(f.run("undo").ok && t.height_at(60, 30).value() == 2.0);
    GIANT_CHECK(f.run("redo").ok && t.height_at(60, 30).value() > 2.0);
    GIANT_CHECK(f.run("undo").ok);
    // Two calls in one merge group (a drag): one undo step.
    const Json dab = {{"op", "flatten"}, {"points", {{10, 10}}}, {"height", -3}, {"strength", 1}, {"falloff", 0}};
    GIANT_CHECK(f.commands.execute("sculpt_terrain", dab, {77, true}).ok);
    Json dab2 = dab;
    dab2["points"] = {{40, 10}};
    GIANT_CHECK(f.commands.execute("sculpt_terrain", dab2, {77, true}).ok);
    GIANT_CHECK(t.height_at(10, 10).value() == -3.0 && t.height_at(40, 10).value() == -3.0);
    GIANT_CHECK(f.run("undo").ok && t.height_at(10, 10).value() == 2.0 && t.height_at(40, 10).value() == 2.0);
    // Nothing there: nothing changes, no undo step; schema and reach checks.
    const usize steps = f.commands.undo_history().size();
    r = f.run("sculpt_terrain", {{"op", "lower"}, {"points", {{5000, 5000}}}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 0 && f.commands.undo_history().size() == steps);
    GIANT_CHECK(!f.run("sculpt_terrain", {{"op", "dig"}, {"points", {{0, 0}}}}).ok);
    GIANT_CHECK(!f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{0, 0}, {100000, 0}}}, {"radius", 100}}).ok);
}

GIANT_TEST("terrain commands: a cave's mouth cut with the hole brush, drawn and solid nowhere, undone, filled") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 64}, {"height", 5}}).ok);
    const Terrain& t = f.state.scene.terrain;
    ai::CommandResult r = f.run("sculpt_terrain", {{"op", "hole"}, {"points", {{60, 30}, {70, 30}}}, {"radius", 3},
                                                   {"falloff", 0}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 2);
    GIANT_CHECK(!t.height_at(64, 30).has_value() && t.height_at(64, 36).value() == 5.0);
    Json got = f.run("get_terrain", {{"points", {{64, 30}, {64, 40}}}}).value;
    GIANT_CHECK(got["heights"][0].is_null() && got["heights"][1] == 5.0);
    // The tile's mesh: no triangle with a corner in the hole; the mouth's outline locked.
    const TileSurface s = tile_surface(tile_heights(t, {0, 0}));
    const u32 row = 65;
    const auto hole = [&](u32 v) { return !t.sample(v % row, v / row).has_value(); };
    usize triangles = s.mesh.indices.size() / 3;
    for (usize k = 0; k < s.mesh.indices.size(); ++k) GIANT_CHECK(s.mesh.indices[k] >= row * row || !hole(s.mesh.indices[k]));
    GIANT_CHECK(triangles < 64u * 64u * 2u);
    // (57, 30): ground beside the mouth (which starts at x 58), locked; ground far from it is not.
    GIANT_CHECK(hole(30 * row + 58) && !hole(30 * row + 57) && s.edge[30 * row + 57] == 1 && s.edge[30 * row + 55] == 0 &&
                s.edge[10 * row + 30] == 0);
    // Other brushes leave it; undo and redo; fill closes it level with the ground.
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{64, 30}}}, {"radius", 8}}).ok);
    GIANT_CHECK(!t.height_at(64, 30).has_value());
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && t.height_at(64, 30).value() == 5.0);
    GIANT_CHECK(f.run("redo").ok && !t.height_at(64, 30).has_value());
    r = f.run("sculpt_terrain", {{"op", "fill"}, {"points", {{60, 30}, {70, 30}}}, {"radius", 5}, {"falloff", 0}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 2 && t.height_at(64, 30).value() == 5.0);
    // Saved with the scene: the hole comes back as a hole.
    GIANT_CHECK(f.run("undo").ok);
    const std::string text = world::save_scene(f.state.scene);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(text, back).has_value() && !back.terrain.height_at(64, 30).has_value());
}

GIANT_TEST("terrain commands: a long drag keeps one copy per tile; undone mid-drag, it starts a new step") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 0}}).ok);
    const Terrain& t = f.state.scene.terrain;
    const usize steps = f.commands.undo_history().size();
    Json dab = {{"op", "raise"}, {"points", {{30, 30}}}, {"radius", 6}, {"strength", 1}, {"falloff", 0}};
    for (int k = 0; k < 200; ++k) GIANT_CHECK(f.commands.execute("sculpt_terrain", dab, {91, true}).ok);
    dab["points"] = {{90, 30}};
    for (int k = 0; k < 50; ++k) GIANT_CHECK(f.commands.execute("sculpt_terrain", dab, {91, true}).ok);
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1);
    GIANT_CHECK(t.height_at(30, 30).value() == 200.0 && t.height_at(90, 30).value() == 50.0);
    const Terrain::Heights end0 = *t.find({0, 0});
    const Terrain::Heights end1 = *t.find({1, 0});
    const u64 version0 = t.version({0, 0});
    GIANT_CHECK(f.run("undo").ok && t.height_at(30, 30).value() == 0.0 && t.height_at(90, 30).value() == 0.0);
    GIANT_CHECK(f.run("redo").ok && *t.find({0, 0}) == end0 && *t.find({1, 0}) == end1);
    GIANT_CHECK(t.version({0, 0}) == version0);
    // Undone in the middle of a drag: the drag's next calls are a new step.
    GIANT_CHECK(f.run("undo").ok);
    dab["points"] = {{30, 30}};
    GIANT_CHECK(f.commands.execute("sculpt_terrain", dab, {91, true}).ok);
    GIANT_CHECK(f.commands.execute("sculpt_terrain", dab, {91, true}).ok);
    GIANT_CHECK(t.height_at(30, 30).value() == 2.0 && f.commands.undo_history().size() == steps + 1);
    GIANT_CHECK(f.run("undo").ok && t.height_at(30, 30).value() == 0.0);
    GIANT_CHECK(f.commands.undo_history().size() == steps);
    // A dab that changes nothing makes no step; a stroke's work is capped.
    dab["strength"] = 0;
    GIANT_CHECK(f.run("sculpt_terrain", dab).value["tiles_changed"] == 0 && f.commands.undo_history().size() == steps);
    Json zigzag = {{"op", "raise"}, {"radius", 0.5}, {"points", Json::array()}};
    for (int k = 0; k < 4096; ++k) zigzag["points"].push_back({k % 2 == 0 ? 1.0 : 60.0, 30.0});
    GIANT_CHECK(!f.run("sculpt_terrain", zigzag).ok); // ~1.9 million dabs
    GIANT_CHECK(!f.run("sculpt_terrain", {{"op", "smooth"}, {"points", {{30, 30}, {3000, 30}}}, {"radius", 2000}}).ok);
}

GIANT_TEST("terrain commands: a height map ending on a cell's edge meets the tile past it") {
    Fixture f;
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() /
        ("giant_height_edge_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".r16");
    {
        std::ofstream out(file, std::ios::binary);
        const char bytes[] = {'\xFF', '\xFF', '\xFF', '\xFF', '\xFF', '\xFF', '\xFF', '\xFF'}; // all white
        out.write(bytes, sizeof(bytes));
    }
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 7}}).ok);
    ai::CommandResult r = f.run("import_height_map", {{"file", file.generic_string()}, {"from", {0, 0}},
                                                      {"to", {64, 64}}, {"low", 0}, {"high", 20}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 2); // cell (0, 0) and the column x = 64 of cell (1, 0)
    const Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(t.height_at(63.9, 10).value() > 19.9 && t.height_at(64.0, 10).value() == 20.0);
    GIANT_CHECK(t.height_at(68.0, 10).value() == 7.0); // past `to`: as it was
    GIANT_CHECK(t.find({0, 1}) == nullptr && t.find({1, 1}) == nullptr); // no tiles made past the edge
    GIANT_CHECK(f.run("undo").ok && t.height_at(64.0, 10).value() == 7.0 && t.size() == 2);
    std::filesystem::remove(file);
}

GIANT_TEST("terrain commands: a height map over the most ground a command takes, ending on a cell's edge, is taken") {
    // (The stress probe's 4 km map over 4 km of ground was refused: the tiles past the edge, which
    // take only a column or row of it, were counted against the limit.)
    Fixture f;
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() /
        ("giant_height_most_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".r16");
    {
        std::ofstream out(file, std::ios::binary);
        const char bytes[] = {'\xFF', '\xFF', '\xFF', '\xFF', '\xFF', '\xFF', '\xFF', '\xFF'}; // all white
        out.write(bytes, sizeof(bytes));
    }
    // 128 samples a side: 1,024 tiles is the most a command takes (32 x 32 cells, 2 km).
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {2048, 2048}}, {"samples", 128}, {"height", 3}}).ok);
    GIANT_CHECK(f.run("create_terrain", {{"from", {2048, 0}}, {"to", {2111, 2111}}, {"height", 3}}).ok);
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 2048}}, {"to", {2047, 2111}}, {"height", 3}}).ok);
    ai::CommandResult r = f.run("import_height_map", {{"file", file.generic_string()}, {"from", {0, 0}},
                                                      {"to", {2048, 2048}}, {"low", 0}, {"high", 20}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 33 * 33);
    const Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(t.height_at(2048.0, 2048.0).value() == 20.0 && t.height_at(2050.0, 10.0).value() == 3.0);
    // One more cell of area is over the limit.
    GIANT_CHECK(!f.run("import_height_map", {{"file", file.generic_string()}, {"from", {0, 0}}, {"to", {2049, 2048}}}).ok);
    std::filesystem::remove(file);
}

GIANT_TEST("terrain commands: ground that would fill half the machine's memory is refused, and says how much fits") {
    // (The landscape stress test: the 16,384 tiles the limits allow were 20 GB and rising.)
    Fixture f;
    f.state.machine_memory = u64{64} << 20; // a machine of 64 MB: 32 MB for the ground, 30 tiles of 64 samples
    GIANT_CHECK(terrain_memory(1, 64) == 64 * 64 * 270 && terrain_memory(16384, 64, false) > (u64{16} << 30));
    // Far tiles coarser (TerrainMeshes::coarse_far): the biggest ground there may be is under 3 GB.
    GIANT_CHECK(terrain_memory(16384, 64) < (u64{4} << 30) && terrain_memory(16384, 64) > (u64{1} << 30));
    GIANT_CHECK(terrain_memory(700, 64) == terrain_memory(700, 64, false) && terrain_memory(5000, 64) < terrain_memory(5001, 64));
    ai::CommandResult r = f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 255}}, {"samples", 64}}); // 32 tiles
    GIANT_CHECK(!r.ok && r.error.find("open_world") != std::string::npos && r.error.find("30 tiles") != std::string::npos);
    GIANT_CHECK(f.state.scene.terrain.empty());
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {383, 319}}, {"samples", 64}}).ok); // 30 tiles
    GIANT_CHECK(f.run("get_terrain").value["memory_mb"] == 31);
    // One more, by any command that adds tiles.
    std::vector<float> heights(64 * 64, 1.0f);
    GIANT_CHECK(!f.run("set_terrain_heights", {{"cell", {40, 40}}, {"heights", heights}}).ok);
    GIANT_CHECK(f.run("set_terrain_heights", {{"cell", {0, 0}}, {"heights", heights}}).ok); // one there already: taken
    f.state.machine_memory = 0; // not known: no limit but the terrain's own
    GIANT_CHECK(f.run("set_terrain_heights", {{"cell", {40, 40}}, {"heights", heights}}).ok);
}

GIANT_TEST("terrain commands: a height map makes ground over an area, black at low and white at high") {
    Fixture f;
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() /
        ("giant_height_map_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".r16");
    {
        // 2 x 2: black on the first row, white on the second.
        std::ofstream out(file, std::ios::binary);
        const char bytes[] = {0, 0, 0, 0, '\xFF', '\xFF', '\xFF', '\xFF'};
        out.write(bytes, sizeof(bytes));
    }
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 7}}).ok);
    ai::CommandResult r = f.run("import_height_map", {{"file", file.generic_string()}, {"from", {0, 0}},
                                                      {"to", {100, 100}}, {"low", -10}, {"high", 30}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 4 && r.value["width"] == 2);
    const Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(t.height_at(0, 0).value() == -10.0 && std::fabs(t.height_at(0, 100).value() - 30.0) < 1e-4);
    GIANT_CHECK(std::fabs(t.height_at(40, 50).value() - 10.0) < 1e-4); // halfway: bilinear
    GIANT_CHECK(t.find({1, 1})->at(16 * 16 - 1) == 30.0f); // past the area on a new tile: the image's edge
    GIANT_CHECK(f.run("undo").ok && t.size() == 1 && t.height_at(10, 10).value() == 7.0);
    GIANT_CHECK(!f.run("import_height_map", {{"file", "no/such/file.r16"}, {"from", {0, 0}}, {"to", {1, 1}}}).ok);
    std::filesystem::remove(file);
}

GIANT_TEST("terrain brush tool: a ray from the camera finds the ground under the pointer") {
    Terrain t;
    t.set_samples(16);
    t.set({0, 0}, Terrain::Heights(256, 3.0f));
    EditorCamera camera;
    camera.position = {32.0, 50.0, 32.0};
    camera.pitch_degrees = -89.0f;
    const Vec3 down = camera_ray(camera, 400.0f, 300.0f, 800.0f, 600.0f); // the middle of the window
    GIANT_CHECK(down.y < -0.99f);
    const auto hit = terrain_ray_hit(t, camera.position, down, 1000.0);
    GIANT_CHECK(hit.has_value() && std::fabs(hit->y - 3.0) < 1e-3 && std::fabs(hit->x - 32.0) < 1.0);
    // Looking up, or away from all ground: no hit.
    GIANT_CHECK(!terrain_ray_hit(t, camera.position, {0.0f, 1.0f, 0.0f}, 1000.0).has_value());
    GIANT_CHECK(!terrain_ray_hit(t, {500.0, 50.0, 500.0}, {0.0f, -1.0f, 0.0f}, 1000.0).has_value());
    // Down into a cave's mouth: met at its rim's height (the hole and fill brushes aim there), not
    // past its far rim under the ground, from straight over it or at a slant across it.
    {
        Terrain holed = t;
        std::vector<CellCoord> changed;
        world::Brush cut;
        cut.op = world::BrushOp::hole;
        cut.radius = 10.0;
        cut.falloff = 0.0f;
        world::apply_brush(holed, cut, 32.0, 32.0, changed);
        const auto in = terrain_ray_hit(holed, camera.position, down, 1000.0);
        GIANT_CHECK(in.has_value() && std::fabs(in->y - 3.0) < 0.2 && std::fabs(in->x - 32.0) < 1.0);
        const Vec3 slant = normalize_or_zero(Vec3{0.3f, -1.0f, 0.0f});
        const auto across = terrain_ray_hit(holed, {20.0, 13.0, 32.0}, slant, 1000.0);
        GIANT_CHECK(across.has_value() && std::fabs(across->y - 3.0) < 0.2 && across->x < 45.0);
    }
    // The left edge of the window looks left of the middle.
    camera.pitch_degrees = 0.0f;
    const Vec3 left = camera_ray(camera, 0.0f, 300.0f, 800.0f, 600.0f);
    GIANT_CHECK(left.x < -0.5f && std::fabs(left.y) < 1e-5f);
}

GIANT_TEST("terrain brush tool: a drag in the viewport sculpts under the pointer, as one undo step") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    f.state.camera.position = {32.0, 40.0, 32.0};
    f.state.camera.pitch_degrees = -89.0f;
    f.state.brush = {true, "raise", 6.0, 1.0f, 0.0f, 0.0f};
    TerrainBrushTool tool;
    const usize steps = f.commands.undo_history().size();
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = 300.0f;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    const Terrain& t = f.state.scene.terrain;
    const double first = t.height_at(32.0, 32.0).value();
    GIANT_CHECK(first > 0.9 && tool.stroking());
    tool.update({}, false, 800.0f, 600.0f, 0.001f, f.state, f.commands); // held still, too soon: no dab
    GIANT_CHECK(t.height_at(32.0, 32.0).value() == first);
    tool.update({}, false, 800.0f, 600.0f, 0.05f, f.state, f.commands); // held: another dab
    GIANT_CHECK(t.height_at(32.0, 32.0).value() > first);
    platform::InputEvent release = press;
    release.down = false;
    tool.update({release}, false, 800.0f, 600.0f, 0.05f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking() && f.commands.undo_history().size() == steps + 1);
    GIANT_CHECK(f.run("undo").ok && t.height_at(32.0, 32.0).value() == 0.0);
    // Over a panel, or with the tool off, a click does nothing.
    tool.update({press}, true, 800.0f, 600.0f, 0.05f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking());
    f.state.brush.enabled = false;
    tool.update({press}, false, 800.0f, 600.0f, 0.05f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking() && t.height_at(32.0, 32.0).value() == 0.0);
}

GIANT_TEST("terrain brush tool: a jump of the pointer starts the stroke again; flatten holds the start's height") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 63}}, {"samples", 16}, {"height", 0}}).ok);
    f.state.camera.position = {32.0, 40.0, 32.0};
    f.state.camera.pitch_degrees = -89.0f;
    f.state.brush = {true, "raise", 4.0, 1.0f, 0.0f, 0.0f};
    TerrainBrushTool tool;
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = 300.0f;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    // The camera flies 160 m with the button held: no ridge between.
    f.state.camera.position.x += 160.0;
    tool.update({}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    const Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(t.height_at(32.0, 32.0).value() > 0.9 && t.height_at(192.0, 32.0).value() > 0.9);
    GIANT_CHECK(t.height_at(36.0, 32.0).value() == 0.0);
    GIANT_CHECK(t.height_at(112.0, 32.0).value() == 0.0);
    platform::InputEvent release = press;
    release.down = false;
    tool.update({release}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    // Flatten: to the ground where the stroke starts (1 m up), not to `height`
    // (the sample 4 m on was not raised).
    f.state.camera.position = {32.0, 40.0, 32.0};
    f.state.brush = {true, "flatten", 8.0, 1.0f, 0.0f, -50.0f};
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    const double start = t.height_at(32.0, 32.0).value();
    GIANT_CHECK(start > 0.9 && std::fabs(t.height_at(36.0, 32.0).value() - start) < 1e-3);
    tool.update({release}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    // The ray reaches far ground in a few thousand steps.
    const auto far_hit = terrain_ray_hit(t, {-15000.0, 100.0, 32.0}, normalize_or_zero(Vec3{1.0f, -0.00662f, 0.0f}),
                                         20000.0);
    GIANT_CHECK(far_hit.has_value() && far_hit->x > 0.0 && far_hit->x < 256.0);
}

GIANT_TEST("terrain brush tool: a fast drag over far ground leaves no gaps") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 63}}, {"samples", 16}, {"height", 0}}).ok);
    // Low over the ground, looking along x at a grazing angle: a pixel is
    // metres of ground there.
    f.state.camera.position = {0.0, 10.0, 32.0};
    f.state.camera.yaw_degrees = -90.0f; // along +x
    f.state.camera.pitch_degrees = -2.0f;
    f.state.brush = {true, "raise", 4.0, 1.0f, 0.0f, 0.0f};
    const Terrain& t = f.state.scene.terrain;
    // Where the pointer starts and ends, on the ground before it is raised.
    const auto near_hit =
        terrain_ray_hit(t, f.state.camera.position,
                        camera_ray(f.state.camera, 400.0f, 368.0f, 800.0f, 600.0f), 1000.0);
    const auto far_hit =
        terrain_ray_hit(t, f.state.camera.position,
                        camera_ray(f.state.camera, 400.0f, 316.0f, 800.0f, 600.0f), 1000.0);
    TerrainBrushTool tool;
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = 368.0f; // ~60 m away
    const Vec3 forward = camera_ray(f.state.camera, 400.0f, 300.0f, 800.0f, 600.0f);
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    platform::InputEvent move = press;
    move.type = platform::InputEvent::Type::mouse_move;
    move.y = 316.0f; // 52 pixels up in a frame: ~150 m away
    tool.update({move}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(forward.x > 0.9f && near_hit && far_hit && far_hit->x - near_hit->x > 50.0);
    for (double x = near_hit->x; x <= far_hit->x; x += 2.0) {
        GIANT_CHECK(t.height_at(x, 32.0).value() > 0.5);
    }
}

GIANT_TEST("terrain brush tool: the pointer over a ridge starts the line again behind it") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {1023, 63}}, {"samples", 16}, {"height", 0}}).ok);
    // A wall 30 m high at x 100 to 108, seen from 40 m up.
    Terrain& t = f.state.scene.terrain;
    Terrain::Heights* wall = t.modify({1, 0});
    for (usize j = 0; j < 16; ++j) {
        for (usize i = 9; i <= 11; ++i) (*wall)[j * 16 + i] = 30.0f; // x = 100, 104, 108
    }
    f.state.camera.position = {0.0, 40.0, 32.0};
    f.state.camera.yaw_degrees = -90.0f;
    f.state.camera.pitch_degrees = -10.0f;
    f.state.brush = {true, "raise", 4.0, 1.0f, 0.0f, 0.0f};
    // The rows of the window just on the wall and just past it.
    const auto hit_x = [&](float y) {
        const auto h = terrain_ray_hit(t, f.state.camera.position, camera_ray(f.state.camera, 400.0f, y, 800.0f, 600.0f),
                                       5000.0);
        return h ? h->x : -1.0;
    };
    float on = 600.0f;
    while (on > 0.0f && hit_x(on - 1.0f) < 150.0) on -= 1.0f; // last row hitting the wall
    GIANT_CHECK(hit_x(on) < 110.0 && hit_x(on - 2.0f) > 200.0);
    // Where the rays land before anything is raised.
    const double behind = hit_x(on - 10.0f);
    const double front = hit_x(on + 20.0f);
    const double back = hit_x(on - 20.0f);
    TerrainBrushTool tool;
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = on;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    platform::InputEvent move = press;
    move.type = platform::InputEvent::Type::mouse_move;
    move.y = on - 10.0f; // ten pixels up: over the top (raised 1 m by the first dab)
    tool.update({move}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    const auto raised_past = [&](double from) { // any ground raised from `from` on
        for (double x = from; x < 1000.0; x += 1.0) {
            if (t.height_at(x, 32.0).value() > 0.5) return true;
        }
        return false;
    };
    GIANT_CHECK(behind > 420.0 && raised_past(420.0)); // dabbed where it landed
    for (double x = 120.0; x < 400.0; x += 4.0) GIANT_CHECK(t.height_at(x, 32.0).value() == 0.0);
    platform::InputEvent release = move;
    release.type = platform::InputEvent::Type::mouse_button;
    release.down = false;
    tool.update({release}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(f.run("undo").ok && !raised_past(120.0) && t.height_at(104.0, 32.0).value() == 30.0);
    // A fast drag over it (40 pixels a frame): the same.
    press.y = on + 20.0f;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    move.y = on - 20.0f;
    tool.update({move}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(front < 100.0 && back > 420.0 && t.height_at(front, 32.0).value() > 0.5 && raised_past(420.0));
    for (double x = 120.0; x < 400.0; x += 4.0) GIANT_CHECK(t.height_at(x, 32.0).value() == 0.0);
}

GIANT_TEST("terrain brush tool: a fast drag over a low crest at a grazing angle does not bridge the valley") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {2047, 63}}, {"samples", 16}, {"height", 0}}).ok);
    // A crest 9 m high 48 m out, seen from 10 m up: the valley behind it is hidden.
    Terrain& t = f.state.scene.terrain;
    Terrain::Heights* crest = t.modify({0, 0});
    for (usize j = 0; j < 16; ++j) {
        (*crest)[j * 16 + 11] = 4.5f; // x = 44
        (*crest)[j * 16 + 12] = 9.0f; // x = 48
        (*crest)[j * 16 + 13] = 4.5f; // x = 52
    }
    f.state.camera.position = {0.0, 10.0, 32.0};
    f.state.camera.yaw_degrees = -90.0f;
    f.state.camera.pitch_degrees = -2.0f;
    f.state.brush = {true, "lower", 4.0, 1.0f, 0.0f, 0.0f}; // (raising would hide the valley more)
    const auto hit_x = [&](float y) {
        const auto h = terrain_ray_hit(t, f.state.camera.position,
                                       camera_ray(f.state.camera, 400.0f, y, 800.0f, 600.0f), 5000.0);
        return h ? h->x : -1.0;
    };
    float on = 600.0f;
    while (on > 0.0f && hit_x(on - 1.0f) < 49.0) on -= 1.0f; // last row hitting the crest's front
    for (const float speed : {6.0f, 20.0f, 40.0f}) { // pixels a frame, ending just over the crest
        const double from = hit_x(on + speed - 2.0f);
        const double to = hit_x(on - 2.0f);
        GIANT_CHECK(from > 0.0 && from < 49.0 && to > 150.0);
        TerrainBrushTool tool;
        platform::InputEvent press;
        press.type = platform::InputEvent::Type::mouse_button;
        press.button = platform::MouseButton::left;
        press.down = true;
        press.x = 400.0f;
        press.y = on + speed - 2.0f;
        tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
        platform::InputEvent move = press;
        move.type = platform::InputEvent::Type::mouse_move;
        move.y = on - 2.0f;
        tool.update({move}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
        platform::InputEvent release = move;
        release.type = platform::InputEvent::Type::mouse_button;
        release.down = false;
        tool.update({release}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
        for (double x = 64.0; x < std::min(to - 10.0, 140.0); x += 4.0) GIANT_CHECK(t.height_at(x, 32.0).value() == 0.0);
        GIANT_CHECK(f.run("undo").ok);
    }
}

GIANT_TEST("terrain commands: paint a layer and erase it, read back, undone in one step a drag; sculpting keeps it") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 2}}).ok);
    const Terrain& t = f.state.scene.terrain;
    const auto weight = [&f](double x, double z, int layer) {
        const ai::CommandResult r = f.run("get_terrain", {{"points", {{x, z}}}});
        GIANT_CHECK(r.ok);
        return r.value["paint"][0][static_cast<usize>(layer - 1)].get<double>();
    };
    ai::CommandResult r = f.run("paint_terrain", {{"layer", 2}, {"points", {{20, 30}, {100, 30}}}, {"radius", 6},
                                                  {"strength", 1}, {"falloff", 0}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 2);
    GIANT_CHECK(r.value.contains("warning")); // no layers set yet: it says so, and paints all the same
    GIANT_CHECK(weight(60, 30, 2) == 1.0 && weight(60, 30, 1) == 0.0 && weight(60, 50, 2) == 0.0);
    GIANT_CHECK(t.height_at(60, 30).value() == 2.0); // heights untouched
    r = f.run("get_terrain");
    GIANT_CHECK(r.ok && r.value["painted_tiles"] == 2);
    GIANT_CHECK(f.run("get_terrain", {{"points", {{5000, 5000}}}}).value["paint"][0].is_null()); // no tile
    GIANT_CHECK(f.run("undo").ok && weight(60, 30, 2) == 0.0 && t.paints().empty());
    GIANT_CHECK(f.run("redo").ok && weight(60, 30, 2) == 1.0);

    // A sculpt over painted ground, undone and redone, keeps the paint.
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{60, 30}}}, {"radius", 6}, {"strength", 1}}).ok);
    GIANT_CHECK(t.height_at(60, 30).value() > 2.0 && weight(60, 30, 2) == 1.0);
    GIANT_CHECK(f.run("undo").ok && t.height_at(60, 30).value() == 2.0 && weight(60, 30, 2) == 1.0);
    GIANT_CHECK(f.run("redo").ok && weight(60, 30, 2) == 1.0);
    GIANT_CHECK(f.run("undo").ok);

    // Erase, as a drag of two calls: one undo step; erased to nothing, no paint is kept.
    const usize steps = f.commands.undo_history().size();
    Json erase = {{"op", "erase"}, {"layer", 2}, {"points", {{20, 30}, {60, 30}}}, {"radius", 6}, {"strength", 1},
                  {"falloff", 0}};
    GIANT_CHECK(f.commands.execute("paint_terrain", erase, {88, true}).ok);
    erase["points"] = {{60, 30}, {100, 30}};
    erase["continues"] = true;
    GIANT_CHECK(f.commands.execute("paint_terrain", erase, {88, true}).ok);
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1 && t.paints().empty());
    GIANT_CHECK(f.run("undo").ok && weight(20, 30, 2) == 1.0 && weight(100, 30, 2) == 1.0);
    // Half strength goes half way; layer 7 is the last; bad layers and ops are refused.
    GIANT_CHECK(f.run("paint_terrain", {{"layer", 7}, {"points", {{60, 10}}}, {"strength", 0.5}, {"falloff", 0}}).ok);
    GIANT_CHECK(std::fabs(weight(60, 10, 7) - 128.0 / 255.0) < 1e-9);
    GIANT_CHECK(!f.run("paint_terrain", {{"layer", 0}, {"points", {{60, 10}}}}).ok);
    GIANT_CHECK(!f.run("paint_terrain", {{"layer", 8}, {"points", {{60, 10}}}}).ok);
    GIANT_CHECK(!f.run("paint_terrain", {{"layer", 2}, {"op", "raise"}, {"points", {{60, 10}}}}).ok);
    GIANT_CHECK(!f.run("paint_terrain", {{"layer", 2}, {"points", {{60, 10}}}, {"strength", 2}}).ok);
    // Nothing there: nothing changes, no undo step.
    const usize now = f.commands.undo_history().size();
    r = f.run("paint_terrain", {{"layer", 2}, {"points", {{5000, 5000}}}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 0 && f.commands.undo_history().size() == now);
    // With a layer there, no warning.
    GIANT_CHECK(f.run("set_terrain_layers", {{"layers", {Json::object(), Json::object(), Json::object()}}}).ok);
    r = f.run("paint_terrain", {{"layer", 2}, {"points", {{60, 50}}}});
    GIANT_CHECK(r.ok && !r.value.contains("warning"));
}

GIANT_TEST("terrain brush tool: paint mode paints the chosen layer under the pointer, as one undo step") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    f.state.camera.position = {32.0, 40.0, 32.0};
    f.state.camera.pitch_degrees = -89.0f;
    f.state.brush = {true, "paint", 6.0, 1.0f, 0.0f, 0.0f};
    f.state.brush.layer = 3;
    TerrainBrushTool tool;
    const usize steps = f.commands.undo_history().size();
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = 300.0f;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    const Terrain& t = f.state.scene.terrain;
    const Terrain::Paint* p = t.paint({0, 0});
    const usize centre = (8 * 16 + 8) * world::k_paint_channels; // the sample at (32, 32)
    GIANT_CHECK(p != nullptr && (*p)[centre + 2] == 255 && (*p)[centre + 1] == 0);
    GIANT_CHECK(t.height_at(32.0, 32.0).value() == 0.0);
    platform::InputEvent release = press;
    release.down = false;
    tool.update({release}, false, 800.0f, 600.0f, 0.05f, f.state, f.commands);
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1);
    // Erase takes it off.
    f.state.brush.op = "erase";
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    tool.update({release}, false, 800.0f, 600.0f, 0.05f, f.state, f.commands);
    GIANT_CHECK(t.paints().empty() && f.commands.undo_history().size() == steps + 2);
    GIANT_CHECK(f.run("undo").ok && t.paint({0, 0}) != nullptr);
    GIANT_CHECK(f.run("undo").ok && t.paints().empty());
}

GIANT_TEST("terrain brush tool: paint after a strong raise sends strength 1; get_terrain reads paint at tile edges") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    f.state.camera.position = {32.0, 40.0, 32.0};
    f.state.camera.pitch_degrees = -89.0f;
    f.state.brush = {true, "paint", 6.0, 5.0f, 0.0f, 0.0f}; // 5 m from a raise
    TerrainBrushTool tool;
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = 300.0f;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(tool.stroking() && f.state.scene.terrain.paint({0, 0}) != nullptr);
    // Past the last sample of a tile with no tile beyond: its own last sample, not null.
    GIANT_CHECK(f.run("paint_terrain", {{"layer", 1}, {"points", {{63, 63}}}, {"radius", 6}, {"falloff", 0},
                                        {"strength", 1}}).ok);
    const ai::CommandResult r = f.run("get_terrain", {{"points", {{63.9, 63.9}, {64.5, 10}}}});
    GIANT_CHECK(r.ok && r.value["heights"][0].is_number() && r.value["paint"][0][0] == 1.0);
    GIANT_CHECK(r.value["paint"][1].is_null() && r.value["heights"][1].is_null());
    // On a tile's far edge, with only it there: its last sample.
    GIANT_CHECK(f.run("get_terrain", {{"points", {{64, 63}}}}).value["paint"][0][0] == 1.0);
    // With a tile past it, the nearest sample is that tile's first, as the brush paints it.
    GIANT_CHECK(f.run("create_terrain", {{"from", {64, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 0}}).ok);
    GIANT_CHECK(f.run("paint_terrain", {{"layer", 2}, {"points", {{64, 8}}}, {"radius", 1}, {"falloff", 0},
                                        {"strength", 1}}).ok);
    const ai::CommandResult both = f.run("get_terrain", {{"points", {{63.9, 8}, {61.9, 8}, {64.1, 8}}}});
    GIANT_CHECK(both.value["paint"][0][1] == 1.0 && both.value["paint"][1][1] == 0.0 &&
                both.value["paint"][2][1] == 1.0);
}

GIANT_TEST("terrain paint sync: hands the renderer only the tiles whose paint changed, all for a new terrain") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    world::Terrain t;
    t.set_samples(8);
    for (i32 x = 0; x < 3; ++x) t.set({x, 0}, Terrain::Heights(64, 0.0f));
    Terrain::Paint p(64 * world::k_paint_channels, 0);
    p[1] = 200;
    GIANT_CHECK(t.set_paint({0, 0}, p) && t.set_paint({1, 0}, p));
    TerrainPaintSync sync;
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 2 && renderer->terrain_paint_tiles() == 2);
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 0); // nothing changed
    (*t.modify_paint({2, 0}))[0] = 5;
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 1 && renderer->terrain_paint_tiles() == 3);
    // Erased and removed tiles leave the renderer.
    GIANT_CHECK(t.set_paint({0, 0}, {}));
    GIANT_CHECK(t.remove({1, 0}).has_value());
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 2 && renderer->terrain_paint_tiles() == 1);
    // A new terrain (a copy, as undo puts back): all of it again.
    world::Terrain other = t;
    sync.update(other, {}, *renderer);
    GIANT_CHECK(sync.sent() == 1 && renderer->terrain_paint_tiles() == 1);
    // Another spacing: the renderer's grid follows, tiles sent at the new size.
    world::Terrain finer;
    finer.set_samples(16);
    finer.set({4, 4}, Terrain::Heights(256, 0.0f));
    GIANT_CHECK(finer.set_paint({4, 4}, Terrain::Paint(256 * world::k_paint_channels, 7)));
    sync.update(finer, {}, *renderer);
    GIANT_CHECK(sync.sent() == 1 && renderer->terrain_paint_tiles() == 1);
    // A painted trail: the tiles under it painted on the worker, its paint over theirs; the same
    // recipe again, nothing; lengthened, only the tiles near its new end; tiles streamed in late
    // under it painted too; gone, the tiles it painted back to their own.
    for (i32 x = 4; x < 7; ++x) finer.set({x, 5}, Terrain::Heights(256, 0.0f));
    world::GroundRecipe recipe;
    world::RecipeStep trail;
    trail.kind = world::RecipeStepKind::path;
    trail.surface = world::PathSurface::trail;
    trail.layer = 2;
    trail.path = {{260.0, 340.0, 3.0f}, {380.0, 340.0, 3.0f}};
    recipe.steps = {trail};
    sync.update(finer, recipe, *renderer);
    GIANT_CHECK(sync.sent() == 0 && sync.waiting() == 2); // (on the worker: no frame waits)
    sync.finish(finer, recipe, *renderer);
    GIANT_CHECK(sync.sent() == 2 && sync.path_tiles() == 2 && sync.waiting() == 0 && renderer->terrain_paint_tiles() == 3);
    sync.finish(finer, recipe, *renderer);
    GIANT_CHECK(sync.sent() == 0);
    recipe.steps[0].path.push_back({500.0, 340.0, 3.0f});
    sync.finish(finer, recipe, *renderer);
    GIANT_CHECK(sync.path_tiles() == 4 && sync.sent() >= 1 && sync.sent() <= 4 && renderer->terrain_paint_tiles() == 4);
    finer.set({7, 5}, Terrain::Heights(256, 0.0f)); // (streamed in under the trail)
    sync.finish(finer, recipe, *renderer);
    GIANT_CHECK(sync.sent() == 1 && renderer->terrain_paint_tiles() == 5);
    GIANT_CHECK(finer.remove({7, 5}).has_value()); // (and out again)
    sync.finish(finer, recipe, *renderer);
    GIANT_CHECK(sync.sent() == 1 && renderer->terrain_paint_tiles() == 4);
    sync.finish(finer, {}, *renderer);
    GIANT_CHECK(sync.path_tiles() == 0 && renderer->terrain_paint_tiles() == 1);
}

GIANT_TEST("terrain commands: a big removal, import and their undo and redo keep every height and weight; dropped steps are freed in shares") {
    Fixture f;
    Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {639, 639}}, {"hills", {{"amplitude", 20}, {"seed", 3}}}}).ok);
    GIANT_CHECK(t.size() == 100);
    GIANT_CHECK(f.run("paint_terrain", {{"layer", 2}, {"points", {{320, 320}}}, {"radius", 500}, {"strength", 1}}).ok);
    const Terrain was = t;
    const auto same = [&] {
        if (t.size() != was.size()) return false;
        for (const auto& [c, h] : was.tiles()) {
            const Terrain::Heights* now = t.find(c);
            const Terrain::Paint* p = was.paint(c);
            const Terrain::Paint* q = t.paint(c);
            if (now == nullptr || *now != h || (p == nullptr) != (q == nullptr) || (p != nullptr && *p != *q)) return false;
        }
        return true;
    };
    GIANT_CHECK(t.paints().size() > 60);
    // Removed (moved into the step), undone, redone, undone.
    GIANT_CHECK(f.run("remove_terrain", {{"all", true}}).ok && t.empty() && t.paints().empty());
    GIANT_CHECK(f.run("undo").ok && same());
    GIANT_CHECK(f.run("redo").ok && t.empty());
    GIANT_CHECK(f.run("undo").ok && same());
    {
        // Undo and redo move the tiles: the very blocks go out of the terrain and come back.
        const float* block = t.find({3, 4})->data();
        const u8* paint = t.paint({5, 5}) != nullptr ? t.paint({5, 5})->data() : nullptr;
        const u64 version = t.version({3, 4});
        GIANT_CHECK(f.run("redo").ok && t.empty() && t.paints().empty());
        GIANT_CHECK(f.run("undo").ok && same());
        GIANT_CHECK(t.find({3, 4})->data() == block && t.version({3, 4}) == version);
        GIANT_CHECK(paint != nullptr && t.paint({5, 5})->data() == paint && t.paint_version({5, 5}) == was.paint_version({5, 5}));
        // Ground come there meanwhile (outside the history): put back by copies, all as it was.
        GIANT_CHECK(f.run("redo").ok && t.empty());
        t.set({0, 0}, Terrain::Heights(usize{t.samples()} * t.samples(), 7.0f));
        GIANT_CHECK(f.run("undo").ok && same());
        GIANT_CHECK(f.run("redo").ok && t.empty());
        GIANT_CHECK(f.run("undo").ok && same());
        // A tile gone meanwhile (streamed out) is not the step's any more: redo takes the rest,
        // and undo leaves what is there then (the tile loaded again) alone.
        const Terrain::Heights gone = *t.find({7, 7});
        GIANT_CHECK(t.remove({7, 7}).has_value());
        GIANT_CHECK(f.run("redo").ok && t.empty());
        t.set({7, 7}, gone);
        GIANT_CHECK(f.run("undo").ok && t.size() == 100 && *t.find({7, 7}) == gone && *t.find({3, 4}) == *was.find({3, 4}));
        GIANT_CHECK(f.run("redo").ok && t.size() == 1); // (not the step's: stays)
        GIANT_CHECK(f.run("undo").ok && t.size() == 100);
        GIANT_CHECK(same() || t.paint({7, 7}) == nullptr);
        if (was.paint({7, 7}) != nullptr) GIANT_CHECK(t.restore_paint({7, 7}, *was.paint({7, 7}), was.paint_version({7, 7})));
        GIANT_CHECK(same());
    }
    // A RAW map over it all: the step keeps no copy of what it made until it is undone.
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "giant_big_import.r16";
    {
        std::ofstream out(file, std::ios::binary);
        for (u32 k = 0; k < 129u * 129u; ++k) {
            const u16 v = static_cast<u16>((k * 2654435761u) >> 16);
            out.put(static_cast<char>(v & 0xFF)).put(static_cast<char>(v >> 8));
        }
    }
    const ai::CommandResult r =
        f.run("import_height_map", {{"file", file.generic_string()}, {"from", {0, 0}}, {"to", {640, 640}}, {"low", -5}, {"high", 60}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 100 && r.value["ms"].contains("read") && r.value["ms"].contains("heights"));
    const Terrain imported = t;
    GIANT_CHECK(!same() && t.paints().size() == was.paints().size()); // (paint stays)
    GIANT_CHECK(f.run("undo").ok && same());
    GIANT_CHECK(f.run("redo").ok);
    bool again = t.size() == imported.size();
    for (const auto& [c, h] : imported.tiles()) again = again && t.find(c) != nullptr && *t.find(c) == h;
    GIANT_CHECK(again);
    GIANT_CHECK(f.run("undo").ok && same());
    std::filesystem::remove(file);
    // A new step drops the undone import: its ground waits to be freed, a share a frame.
    GIANT_CHECK(f.state.ground_trash->waiting() >= 100); // (the import's own steps and the copies of the removal's fall back)
    for (int k = 0; k < 100; ++k) f.state.ground_trash->free_some();
    GIANT_CHECK(f.state.ground_trash->waiting() == 0);
    GIANT_CHECK(f.run("remove_terrain", {{"from", {0, 0}}, {"to", {10, 10}}}).ok);
    const usize waiting = f.state.ground_trash->waiting();
    GIANT_CHECK(waiting >= 200); // 100 tiles' heights twice (before and after), and paint
    f.state.ground_trash->free_some();
    GIANT_CHECK(f.state.ground_trash->waiting() == waiting - FreeInShares::k_a_frame);
    for (int k = 0; k < 100; ++k) f.state.ground_trash->free_some();
    GIANT_CHECK(f.state.ground_trash->waiting() == 0);
}

GIANT_TEST("terrain paint: thousands of tiles painted, removed or put back reach the renderer a share a frame") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    world::Terrain t; // 65 samples: 33,800 bytes of paint a tile
    const usize n = t.samples();
    const usize a_frame = TerrainPaintSync::k_send_bytes / (n * n * world::k_paint_channels);
    Terrain::Paint p(n * n * world::k_paint_channels, 0);
    p[2] = 99;
    const i32 side = 20;
    for (i32 z = 0; z < side; ++z) {
        for (i32 x = 0; x < side; ++x) {
            t.set({x, z}, Terrain::Heights(n * n, 0.0f));
            GIANT_CHECK(t.set_paint({x, z}, p));
        }
    }
    TerrainPaintSync sync;
    sync.update(t, {}, *renderer);
    GIANT_CHECK(a_frame >= 64 && a_frame < 400);
    GIANT_CHECK(sync.sent() == a_frame && sync.to_send() == 400 - a_frame && renderer->terrain_paint_tiles() == a_frame);
    // One painted again while it waits is sent once, as it is then; one already sent goes again.
    (*t.modify_paint({0, 0}))[0] = 7;
    (*t.modify_paint({side - 1, side - 1}))[0] = 7;
    usize sent = sync.sent(), updates = 1;
    while (sync.to_send() != 0 && updates < 100) {
        sync.update(t, {}, *renderer);
        GIANT_CHECK(sync.sent() <= a_frame);
        sent += sync.sent();
        ++updates;
    }
    GIANT_CHECK(sent >= 401 && sent <= 402 && updates == (sent + a_frame - 1) / a_frame);
    GIANT_CHECK(renderer->terrain_paint_tiles() == 400);
    // All removed one by one: sixteen times as many a frame as painted ones.
    for (i32 z = 0; z < side; ++z) {
        for (i32 x = 0; x < side; ++x) t.remove({x, z});
    }
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 400 && sync.to_send() == 0 && renderer->terrain_paint_tiles() == 0);
    // Everything at once (a clear): dropped at once, what is there after sent a share a frame.
    for (i32 x = 0; x < side * 10; ++x) {
        t.set({x, 0}, Terrain::Heights(n * n, 0.0f));
        GIANT_CHECK(t.set_paint({x, 0}, p));
    }
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.to_send() == 200 - a_frame);
    t.clear();
    t.set({3, 3}, Terrain::Heights(n * n, 0.0f));
    GIANT_CHECK(t.set_paint({3, 3}, p));
    sync.update(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 1 && sync.to_send() == 0 && renderer->terrain_paint_tiles() == 1);
    // finish() waits for none.
    for (i32 x = 0; x < side * 10; ++x) {
        t.set({x, 1}, Terrain::Heights(n * n, 0.0f));
        GIANT_CHECK(t.set_paint({x, 1}, p));
    }
    sync.finish(t, {}, *renderer);
    GIANT_CHECK(sync.sent() == 200 && sync.to_send() == 0 && renderer->terrain_paint_tiles() == 201);
}

GIANT_TEST("terrain meshes: how far a tile from every 2nd, 4th and 8th sample lies from its samples") {
    Terrain t;
    t.set_samples(64);
    t.set({0, 0}, Terrain::Heights(64 * 64, 2.0f));
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) t.set({x, z}, Terrain::Heights(64 * 64, 2.0f));
    }
    TileDeviation d = tile_deviation(tile_heights(t, {0, 0}));
    GIANT_CHECK(d.by[0] == 0.0f && d.by[1] == 0.0f && d.by[2] == 0.0f);
    // A slope is no error either (the triangles lie in it).
    {
        Terrain::Heights& h = *t.modify({0, 0});
        for (usize j = 0; j < 64; ++j) {
            for (usize i = 0; i < 64; ++i) h[j * 64 + i] = 2.0f + 0.5f * static_cast<float>(i) + 0.25f * static_cast<float>(j);
        }
    }
    {
        Terrain::Heights& h = *t.modify({1, 0});
        for (usize j = 0; j < 64; ++j) {
            for (usize i = 0; i < 64; ++i) h[j * 64 + i] = 2.0f + 0.5f * static_cast<float>(i + 64) + 0.25f * static_cast<float>(j);
        }
    }
    {
        Terrain::Heights& h = *t.modify({0, 1});
        for (usize j = 0; j < 64; ++j) {
            for (usize i = 0; i < 64; ++i) h[j * 64 + i] = 2.0f + 0.5f * static_cast<float>(i) + 0.25f * static_cast<float>(j + 64);
        }
    }
    {
        Terrain::Heights& h = *t.modify({1, 1});
        for (usize j = 0; j < 64; ++j) {
            for (usize i = 0; i < 64; ++i) h[j * 64 + i] = 2.0f + 0.5f * static_cast<float>(i + 64) + 0.25f * static_cast<float>(j + 64);
        }
    }
    d = tile_deviation(tile_heights(t, {0, 0}));
    GIANT_CHECK(d.by[0] < 1e-3f && d.by[1] < 1e-3f && d.by[2] < 1e-3f);
    // A 3 m spike on a sample every stride skips: all of it is lost; on one a stride of 2 keeps
    // (but 4 and 8 skip): the samples beside it are half of it off (a spike 2 m wide for one of 1).
    t.modify({0, 0})->at(21 * 64 + 33) += 3.0f;
    d = tile_deviation(tile_heights(t, {0, 0}));
    GIANT_CHECK(std::abs(d.by[0] - 3.0f) < 1e-3f && std::abs(d.by[1] - 3.0f) < 1e-3f && std::abs(d.by[2] - 3.0f) < 1e-3f);
    t.modify({0, 0})->at(21 * 64 + 33) -= 3.0f;
    t.modify({0, 0})->at(22 * 64 + 34) += 3.0f;
    d = tile_deviation(tile_heights(t, {0, 0}));
    GIANT_CHECK(std::abs(d.by[0] - 1.5f) < 1e-3f && std::abs(d.by[1] - 3.0f) < 1e-3f && std::abs(d.by[2] - 3.0f) < 1e-3f);
    // A coarse tile's surface: 16 x 16 squares over the same 64 m, each vertex where the fine tile
    // has one, with the same height and the same normal (so both are lit alike where they meet).
    TileHeights fine = tile_heights(t, {0, 0});
    fine.skirt = 8.0f;
    TileHeights coarse = fine;
    coarse.stride = 4;
    const TileSurface whole = tile_surface(fine);
    const TileSurface surface = tile_surface(coarse);
    GIANT_CHECK(surface.mesh.vertices[16].position.x == 64.0f && surface.mesh.vertices[17 * 16].position.z == 64.0f);
    bool same = true;
    for (u32 j = 0; j <= 16; ++j) {
        for (u32 i = 0; i <= 16; ++i) {
            const geometry::Vertex& a = surface.mesh.vertices[j * 17 + i];
            const geometry::Vertex& b = whole.mesh.vertices[(4 * j) * 65 + 4 * i];
            same = same && a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z &&
                   a.normal.x == b.normal.x && a.normal.y == b.normal.y && a.normal.z == b.normal.z;
        }
    }
    GIANT_CHECK(same);
    // (The ground's own squares: 16 x 16 x 2 triangles, then the skirts'.)
    GIANT_CHECK(surface.mesh.indices.size() >= 16u * 16u * 6u && surface.mesh.indices.size() < whole.mesh.indices.size() / 8);
    // Along the edges alone: the spike is inside, the edges straight.
    GIANT_CHECK(d.edge < 1e-3f);
    t.modify({0, 0})->at(0 * 64 + 33) += 2.0f; // on the tile's first row: an edge
    GIANT_CHECK(std::abs(tile_deviation(tile_heights(t, {0, 0})).edge - 2.0f) < 1e-3f);
    // Samples that do not leave 8 squares a side: never coarser.
    Terrain small;
    small.set_samples(16);
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) small.set({x, z}, Terrain::Heights(256, 0.0f));
    }
    d = tile_deviation(tile_heights(small, {0, 0}));
    GIANT_CHECK(d.by[0] == 0.0f && std::isinf(d.by[1]) && std::isinf(d.by[2]));
}

GIANT_TEST("terrain meshes: far tiles are built from fewer samples where it does not show, finer as the camera nears") {
    Terrain t;
    t.set_samples(64);
    // A row of level tiles 3 wide and 80 long (5 km), one rough tile far along it.
    for (i32 x = 0; x < 80; ++x) {
        for (i32 z = -1; z <= 1; ++z) t.set({x, z}, Terrain::Heights(64 * 64, 5.0f));
    }
    {
        Terrain::Heights& h = *t.modify({10, 0}); // 0.3 m bumps on every other sample
        for (usize j = 8; j < 56; ++j) {
            for (usize i = 8; i < 56; ++i) h[j * 64 + i] += ((i + j) % 2 == 1) ? 0.3f : 0.0f;
        }
    }
    {
        Terrain::Heights& h = *t.modify({70, 0}); // 3 m ones
        for (usize j = 8; j < 56; ++j) {
            for (usize i = 8; i < 56; ++i) h[j * 64 + i] += ((i + j) % 2 == 1) ? 3.0f : 0.0f;
        }
    }
    TerrainMeshes m(nullptr);
    m.skirt_depth = 8.0f;
    // No camera told: every tile from every sample, as before.
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 240 && m.stats().coarse == 0 && m.stride({40, 0}) == 1);
    const u64 fine_triangles = m.stats().triangles;
    // The camera at the row's start.
    m.set_camera({32.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stride({0, 0}) == 1 && m.stride({1, 1}) == 1 && m.stride({2, 0}) == 1); // within coarse_from (128 m)
    GIANT_CHECK(m.stride({4, 0}) == 8 && m.stride({40, -1}) == 8 && m.stride({78, 0}) == 8);  // level: the coarsest at once
    // The rough one, 0.3 m wrong from every 2nd sample, 600 m off (0.18 m allowed): from every sample.
    GIANT_CHECK(m.stride({10, 0}) == 1);
    // The very rough one, at 4.4 km: 3 m is over what its distance allows (1.3 m), but vertices
    // 2 m apart are near enough from over 1 km, 4 m from over 2 km (every 8th only by its error).
    GIANT_CHECK(m.stride({70, 0}) == 4);
    GIANT_CHECK(m.stats().coarse > 150 && m.stats().triangles < fine_triangles / 2 && m.stats().restriding == 0);
    // The camera nearer the very rough one (1.5 km off): every 2nd sample now. Nearer than 1 km: every one.
    // The rough one is 2.3 km behind: 0.3 m is well within the 0.68 m allowed there (under 0.6 of it).
    m.set_camera({70.0 * 64.0 - 1500.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stride({70, 0}) == 2 && m.stride({0, 0}) == 8 && m.stride({10, 0}) == 8);
    m.set_camera({70.0 * 64.0 - 700.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stride({70, 0}) == 1);
    // A crater stomped into a level far tile: built again as rough as it now is.
    const u32 before = m.stride({30, 0});
    {
        Terrain::Heights& h = *t.modify({30, 0});
        for (usize j = 8; j < 56; ++j) {
            for (usize i = 8; i < 56; ++i) h[j * 64 + i] -= ((i + j) % 2 == 1) ? 2.0f : 0.0f;
        }
    }
    m.finish(t);
    GIANT_CHECK(before == 8 && m.stride({30, 0}) == 2); // 2 km off: 2 m is over 0.6 m; every 2nd from 1 km
    // Off: all from every sample again. On: coarse again.
    m.coarse_far = false;
    m.finish(t);
    GIANT_CHECK(m.stats().coarse == 0 && m.stride({0, 0}) == 1);
    m.coarse_far = true;
    m.finish(t);
    GIANT_CHECK(m.stats().coarse > 150);
    // Without skirts tiles of different strides would gape: all from every sample.
    m.skirt_depth = 0.0f;
    m.finish(t);
    GIANT_CHECK(m.stats().coarse == 0);
}

GIANT_TEST("terrain meshes: tiles to draw finer or coarser wait behind changes to the ground, the finer first") {
    Terrain t;
    t.set_samples(64);
    for (i32 x = 0; x < 40; ++x) {
        for (i32 z = -1; z <= 1; ++z) t.set({x, z}, Terrain::Heights(64 * 64, 5.0f));
    }
    TerrainMeshes m(nullptr);
    m.skirt_depth = 8.0f;
    m.start_ms_per_frame = TerrainMeshes::k_loading_start_ms;
    m.upload_ms_per_frame = TerrainMeshes::k_loading_upload_ms;
    m.set_camera({32.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stride({0, 0}) == 1 && m.stride({38, 0}) == 8);
    const u64 built = m.stats().built;
    // The camera cut to the far end: frames of play look over coarse_checks tiles each and take
    // a few into the queue at a time; in the end those by the camera are fine, those left behind coarse.
    m.set_camera({38.5 * 64.0, 7.0, 32.0});
    m.coarse_checks = 16;
    m.update(t);
    // (The tiles round the camera are looked over at once, 16 of the rest: no more are waiting.)
    GIANT_CHECK(m.stats().restriding + m.stats().building > 0 && m.stats().restriding + m.stats().building <= 16 + 81);
    // A change to the ground meanwhile is looked at in this very frame's queue.
    t.modify({20, 0})->at(100) = 9.0f;
    for (u32 frame = 0; frame < 20000 && (m.stride({38, 0}) != 1 || m.stride({0, 0}) != 8 || m.stats().building != 0 || m.stats().restriding != 0); ++frame) {
        m.update(t);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK(m.stride({38, 0}) == 1 && m.stride({37, -1}) == 1 && m.stride({0, 0}) == 8 && m.stride({20, 0}) == 2);
    GIANT_CHECK(m.stats().building == 0 && m.stats().restriding == 0 && m.stats().built > built);
    // Nothing more to do: frames build nothing.
    const u64 settled = m.stats().built;
    for (u32 frame = 0; frame < 40; ++frame) m.update(t);
    GIANT_CHECK(m.stats().built == settled);
}

GIANT_TEST("terrain meshes: with a renderer, a tile built finer or coarser takes its old mesh's place and none is left behind") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    Terrain t;
    t.set_samples(64);
    for (i32 x = 0; x < 12; ++x) {
        for (i32 z = -1; z <= 1; ++z) t.set({x, z}, Terrain::Heights(64 * 64, 5.0f));
    }
    const u32 before = renderer->live_counts().meshes;
    TerrainMeshes m(renderer.get());
    m.skirt_depth = 8.0f;
    m.set_camera({32.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 36 && m.stride({0, 0}) == 1 && m.stride({10, 0}) == 8);
    GIANT_CHECK(renderer->live_counts().meshes == before + 36);
    const render::MeshId near_was = m.mesh({0, 0});
    const render::MeshId far_was = m.mesh({10, 0});
    GIANT_CHECK(near_was != render::k_no_mesh && far_was != render::k_no_mesh);
    // The camera at the other end: both are built again and swapped in (Renderer::replace_mesh).
    m.set_camera({10.5 * 64.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stride({0, 0}) == 8 && m.stride({10, 0}) == 1);
    GIANT_CHECK(m.mesh({0, 0}) != render::k_no_mesh && m.mesh({10, 0}) != render::k_no_mesh);
    GIANT_CHECK(renderer->live_counts().meshes == before + 36);
    // While another's mesh is drawn in a tile's place, its own is still built again for the camera.
    m.draw_instead({0, 0}, renderer->builtin(render::BuiltinMesh::cube));
    m.set_camera({32.0, 7.0, 32.0});
    m.finish(t);
    GIANT_CHECK(m.stride({0, 0}) == 1 && m.mesh({0, 0}) == renderer->builtin(render::BuiltinMesh::cube));
    m.draw_instead({0, 0}, render::k_no_mesh);
    GIANT_CHECK(m.mesh({0, 0}) != render::k_no_mesh && renderer->live_counts().meshes == before + 36);
    // A change to the ground is another surface: built and swapped in as ever.
    t.modify({0, 0})->at(100) = 9.0f;
    m.finish(t);
    GIANT_CHECK(m.stats().tiles == 36 && renderer->live_counts().meshes == before + 36);
}

GIANT_TEST("terrain: the renderer asks the scene's land for heights, holes and its edge, and sees every change") {
    using At = render::GroundHeights::At;
    SceneGround ground;
    double h = 0.0;
    GIANT_CHECK(ground.height(1.0, 1.0, h) == At::none); // (no land yet)
    Terrain land;
    ground.follow(land);
    GIANT_CHECK(ground.height(1.0, 1.0, h) == At::none);
    const u64 empty = ground.version();
    Terrain::Heights flat(static_cast<usize>(land.samples()) * land.samples(), 12.5f);
    land.set({0, 0}, flat);
    const u64 made = ground.version();
    GIANT_CHECK(made != empty);
    GIANT_CHECK(ground.height(10.25, 20.75, h) == At::land && std::abs(h - 12.5) < 1e-6);
    GIANT_CHECK(ground.height(-10.0, 20.0, h) == At::none);
    (*land.modify({0, 0}))[static_cast<usize>(land.samples()) * 20 + 10] = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(ground.version() != made);
    GIANT_CHECK(ground.height(10.0 * land.spacing(), 20.0 * land.spacing(), h) == At::hole);
    const Terrain other = land; // (another scene's land, as many edits made)
    SceneGround second;
    second.follow(other);
    GIANT_CHECK(second.version() != ground.version());
}
