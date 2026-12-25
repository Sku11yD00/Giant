#include "terrain_meshes.h"

#include "giant/core/free_later.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

namespace giant::editor {

TileHeights tile_heights(const world::Terrain& terrain, world::CellCoord cell) {
    TileHeights out;
    out.samples = terrain.samples();
    out.spacing = terrain.spacing();
    const i64 n = out.samples;
    const i64 side = n + 3;
    out.heights.resize(static_cast<usize>(side * side));
    const i64 i0 = i64{cell.x} * n;
    const i64 j0 = i64{cell.z} * n;
    const world::Terrain::Heights* own = terrain.find(cell);
    for (i64 j = -1; j <= n + 1; ++j) {
        float* row = out.heights.data() + (j + 1) * side;
        if (own != nullptr && j >= 0 && j < n) {
            // The tile's own samples straight from its row; only the ring
            // around it is looked up.
            std::copy_n(own->data() + j * n, n, row + 1);
            for (const i64 i : {i64{-1}, n, n + 1}) {
                const std::optional<float> h = terrain.sample(i0 + i, j0 + j, &cell);
                row[i + 1] = h ? *h : std::numeric_limits<float>::quiet_NaN();
            }
            continue;
        }
        for (i64 i = -1; i <= n + 1; ++i) {
            const std::optional<float> h = terrain.sample(i0 + i, j0 + j, &cell);
            row[i + 1] = h ? *h : std::numeric_limits<float>::quiet_NaN();
        }
    }
    return out;
}

TileDeviation tile_deviation(const TileHeights& in) {
    TileDeviation out;
    const float none = std::numeric_limits<float>::infinity();
    const u32 n = in.samples;
    const u32 side = n + 3;
    const auto h = [&](u32 i, u32 j) { return in.heights[usize{j + 1} * side + i + 1]; }; // vertex (i, j)
    // (Its own vertices: the ring past them only turns normals, one-sided where it has no ground.)
    for (u32 j = 0; j <= n; ++j) {
        for (u32 i = 0; i <= n; ++i) {
            if (std::isnan(h(i, j))) {
                out.by[0] = out.by[1] = out.by[2] = none;
                return out;
            }
        }
    }
    for (u32 k = 0; k < 3; ++k) {
        const u32 s = 2u << k;
        if (n % s != 0 || n / s < 8) {
            out.by[k] = none;
            continue;
        }
        const float step = 1.0f / static_cast<float>(s);
        float worst = 0.0f;
        for (u32 j = 0; j <= n; ++j) {
            const u32 j0 = std::min(j / s, n / s - 1) * s;
            const float v = static_cast<float>(j - j0) * step;
            for (u32 i = 0; i <= n; ++i) {
                const u32 i0 = std::min(i / s, n / s - 1) * s;
                const float u = static_cast<float>(i - i0) * step;
                // (The square's two triangles, split as tile_surface splits them.)
                const float h00 = h(i0, j0), h11 = h(i0 + s, j0 + s);
                const float flat = u <= v ? h00 + (h11 - h(i0, j0 + s)) * u + (h(i0, j0 + s) - h00) * v
                                          : h00 + (h(i0 + s, j0) - h00) * u + (h11 - h(i0 + s, j0)) * v;
                worst = std::max(worst, std::abs(flat - h(i, j)));
            }
        }
        out.by[k] = worst;
    }
    // Along its four edges, from every 8th sample (or the coarsest stride there is): the most a
    // neighbour of another stride can gape from it there, which the skirts must cover.
    for (u32 k = 3; k-- > 0;) {
        const u32 s = 2u << k;
        if (std::isinf(out.by[k])) continue;
        float worst = 0.0f;
        for (u32 i = 0; i <= n; ++i) {
            const u32 i0 = std::min(i / s, n / s - 1) * s;
            const float u = static_cast<float>(i - i0) / static_cast<float>(s);
            for (const u32 e : {0u, n}) {
                worst = std::max(worst, std::abs(h(i0, e) + (h(i0 + s, e) - h(i0, e)) * u - h(i, e)));
                worst = std::max(worst, std::abs(h(e, i0) + (h(e, i0 + s) - h(e, i0)) * u - h(e, i)));
            }
        }
        out.edge = worst;
        break;
    }
    return out;
}

namespace {

// The rise per metre at a sample from those either side (`before` or
// `after` NaN where there is no ground: one-sided there).
float slope(float before, float at, float after, float spacing) {
    const bool b = !std::isnan(before);
    const bool a = !std::isnan(after);
    if (a && b) return (after - before) / (2.0f * spacing);
    if (a) return (after - at) / spacing;
    if (b) return (at - before) / spacing;
    return 0.0f;
}

} // namespace

namespace {

// Cuts a simple polygon in a vertical wall (its corners in order, counter-clockwise seen with
// `along` to the right and up up) into triangles inside it, by clipping ears; corners in a
// straight line with their neighbours stay corners of bigger triangles.
template <class Emit>
void cut_wall(const std::vector<geometry::Vertex>& vertices, std::vector<u32> left, Vec3 along, Emit emit) {
    const auto at = [&](u32 v) {
        const Vec3 p = vertices[v].position;
        return std::array<float, 2>{dot(p, along), p.y};
    };
    const auto turn = [](std::array<float, 2> a, std::array<float, 2> b, std::array<float, 2> c) {
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    };
    while (left.size() > 3) {
        const usize count = left.size();
        bool clipped = false;
        for (usize i = 0; i < count && !clipped; ++i) {
            const u32 a = left[(i + count - 1) % count], b = left[i], c = left[(i + 1) % count];
            const auto pa = at(a), pb = at(b), pc = at(c);
            if (turn(pa, pb, pc) <= 1e-6f) continue; // (a dent, or in line)
            bool inside = false;
            // (A dent or an in-line corner on the ear's edge counts as in it: clipped over, a dent
            // on the new side would leave the triangle standing over it, an in-line top unused.)
            for (usize j = 0; j < count; ++j) {
                const u32 v = left[j];
                if (v == a || v == b || v == c) continue;
                const auto p = at(v);
                if (turn(at(left[(j + count - 1) % count]), p, at(left[(j + 1) % count])) > 1e-6f) continue;
                inside = inside || (turn(pa, pb, p) >= 0.0f && turn(pb, pc, p) >= 0.0f && turn(pc, pa, p) >= 0.0f);
            }
            if (inside) continue;
            emit(a, b, c);
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
        }
        if (!clipped) break; // (only corners in line are left: nothing to fill)
    }
    if (left.size() == 3 && turn(at(left[0]), at(left[1]), at(left[2])) > 1e-6f) emit(left[0], left[1], left[2]);
}

} // namespace

TileSurface tile_surface(const TileHeights& in) {
    TileSurface out;
    // A vertex at every `every`-th sample (TileHeights::stride), with the normal the heights
    // give there, as a tile from every sample has it: tiles of different strides are lit alike
    // where they meet, and one built finer or coarser does not change its shading.
    const u32 every = std::max(in.stride, 1u);
    const u32 n = in.samples / every;
    const u32 side = in.samples + 3;
    const u32 row = n + 1; // vertices a row
    const float fine = static_cast<float>(in.spacing);
    const float s = fine * static_cast<float>(every);
    const auto h = [&](u32 i, u32 j) { return in.heights[usize{j} * side + i]; }; // samples from -1, shifted by one
    const auto ground = [&](u32 i, u32 j) { return !std::isnan(h(i * every + 1, j * every + 1)); }; // vertex (i, j)
    out.mesh.vertices.resize(usize{row} * row);
    out.edge.resize(usize{row} * row);
    // Which edge vertices are locked: with skirts, every (n / 8)th (corners included), so far
    // levels thin the edges too; where neighbours drawn at different levels meet, the sliver
    // between them (a few times the sum of their errors) falls on the skirts.
    // Every one locked kept a 64-sample tile at 1,280 triangles at its farthest, 1,024 of them
    // skirt. Without skirts every edge vertex is locked, so tiles meet exactly.
    const u32 stride = in.skirt > 0.0f ? std::max(1u, n / 8) : 1u;
    const auto locked = [&](u32 i, u32 j) {
        const bool x_edge = i == 0 || i == n;
        const bool z_edge = j == 0 || j == n;
        return (x_edge && j % stride == 0) || (z_edge && i % stride == 0) || (x_edge && j == n) || (z_edge && i == n);
    };
    // A hole's outline (ground beside a sample with none: a cave's mouth) is locked too, so far
    // levels never move it off the cave mesh that fills it.
    const auto at_hole = [&](u32 fi, u32 fj) {
        if (std::isnan(h(fi + 1, fj + 1))) return false;
        for (u32 b = fj; b <= fj + 2; ++b) {
            for (u32 a = fi; a <= fi + 2; ++a) {
                // (Its own samples and the next tiles' first row and column, which are never NaN for want of
                // a tile; the ring past them is NaN at the world's edge too, so a neighbour's hole there is
                // left to the edge's own locks.)
                if (std::isnan(h(a, b)) && a >= 1 && b >= 1 && a <= in.samples + 1 && b <= in.samples + 1) return true;
            }
        }
        return false;
    };
    for (u32 j = 0; j <= n; ++j) {
        for (u32 i = 0; i <= n; ++i) {
            const usize v = usize{j} * row + i;
            const u32 fi = i * every, fj = j * every; // its sample
            const float y = ground(i, j) ? h(fi + 1, fj + 1) : 0.0f; // no ground: no triangle uses it
            const float dx = slope(h(fi, fj + 1), y, h(fi + 2, fj + 1), fine);
            const float dz = slope(h(fi + 1, fj), y, h(fi + 1, fj + 2), fine);
            out.mesh.vertices[v].position = {static_cast<float>(i) * s, y, static_cast<float>(j) * s};
            out.mesh.vertices[v].normal = normalize_or_zero(Vec3{-dx, 1.0f, -dz}); // y is 1: never zero
            out.edge[v] = locked(i, j) || at_hole(fi, fj) ? 1 : 0;
        }
    }
    out.mesh.indices.reserve(usize{n} * n * 6);
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const u32 v00 = j * row + i;
            const u32 v10 = v00 + 1;
            const u32 v01 = v00 + row;
            const u32 v11 = v01 + 1;
            // Split on the (0, 0)-(1, 1) diagonal, as world::Terrain::height_at;
            // counter-clockwise seen from above. A triangle with a corner
            // where there is no ground is left out.
            const bool g00 = ground(i, j);
            const bool g11 = ground(i + 1, j + 1);
            if (g00 && g11 && ground(i, j + 1)) out.mesh.indices.insert(out.mesh.indices.end(), {v00, v01, v11});
            if (g00 && g11 && ground(i + 1, j)) out.mesh.indices.insert(out.mesh.indices.end(), {v00, v11, v10});
        }
    }
    if (in.skirt > 0.0f) {
        // A wall hanging from each edge, seen from both sides, to fill the
        // gaps where a coarser or finer tile meets this one. Its bottom has
        // corners only under the locked tops (every stride-th), all locked:
        // as far levels drop the tops between, the wall's top follows them
        // but the wall can never fold away. (Bottoms under every top, unlocked, folded up into the tops
        // at no cost to the simplifier, and the walls vanished.) A span
        // with no ground at some top keeps a bottom under each top it has,
        // its tops locked too, so a hole's outline is the same either side.
        // The wall's own corners: a bottom, or a top's twin (the top's place and normal, another
        // uv, which the ground's shading never reads: a seam). The simplifier keeps the seam
        // between the ground's edge and its wall whole: a top only slides along the edge with
        // its twin, never into the tile, so the wall stays upright under the edge.
        const auto corner_at = [&](u32 v, float y, u8 lock) {
            geometry::Vertex corner = out.mesh.vertices[v];
            corner.position.y = y;
            corner.uv.u += 1.0f;
            out.mesh.vertices.push_back(corner);
            out.edge.push_back(lock);
            return static_cast<u32>(out.mesh.vertices.size() - 1);
        };
        const auto bottom_at = [&](u32 v, float y, Vec3) { return corner_at(v, y, 1); };
        const auto both_ways = [&](u32 a, u32 b, u32 c) {
            out.mesh.indices.insert(out.mesh.indices.end(), {a, b, c, a, c, b});
        };
        const auto edge = [&](u32 i0, u32 j0, u32 di, u32 dj, Vec3 out_of_tile) {
            // One side, facing out of the tile: the ground's edge and the wall then fold along
            // one seam, which the simplifier keeps whole (a gap shows only the higher tile's
            // wall, from the lower's side: its outer face).
            const auto outward = [&](u32 a, u32 b, u32 c) {
                const Vec3 pa = out.mesh.vertices[a].position;
                const Vec3 facing = cross(out.mesh.vertices[b].position - pa, out.mesh.vertices[c].position - pa);
                if (dot(facing, out_of_tile) >= 0.0f) {
                    out.mesh.indices.insert(out.mesh.indices.end(), {a, b, c});
                } else {
                    out.mesh.indices.insert(out.mesh.indices.end(), {a, c, b});
                }
            };
            const Vec3 along{static_cast<float>(di), 0.0f, static_cast<float>(dj)};
            const auto cut_into_triangles = [&](const std::vector<u32>& outline, auto emit) {
                cut_wall(out.mesh.vertices, outline, along, emit);
            };
            const auto top_of = [&](u32 k) { return (j0 + k * dj) * row + (i0 + k * di); };
            const auto has = [&](u32 k) { return ground(i0 + k * di, j0 + k * dj); };
            std::vector<u32> twins(n + 1, ~0u);
            const auto twin_of = [&](u32 k) {
                if (twins[k] == ~0u) {
                    const u32 top = top_of(k);
                    if (out.edge[top] == 0) out.edge[top] = geometry::k_vertex_seam;
                    twins[k] = corner_at(top, out.mesh.vertices[top].position.y, out.edge[top]);
                }
                return twins[k];
            };
            for (u32 first = 0; first < n; first += stride) {
                const u32 last = std::min(first + stride, n);
                bool whole = true;
                float lowest = std::numeric_limits<float>::max();
                for (u32 k = first; k <= last; ++k) {
                    whole = whole && has(k);
                    if (has(k)) lowest = std::min(lowest, out.mesh.vertices[top_of(k)].position.y);
                }
                if (whole) {
                    // (Straight below the span's lowest top, so every top stays above the bottom.)
                    // The wall is the span's outline (its tops, then the two bottoms) cut into
                    // triangles, so no triangle stands above the edge, however it dips or climbs
                    // (a fan from the first top stood up out of a river bed's hollow, a fin its
                    // sun shadow drew as a dark line along the tile's edge). As a level drops
                    // tops between, the triangles next to them grow along the edge.
                    const u32 b0 = bottom_at(top_of(first), lowest - in.skirt, out_of_tile);
                    const u32 b1 = bottom_at(top_of(last), lowest - in.skirt, out_of_tile);
                    std::vector<u32> outline{b0, b1};
                    for (u32 k = last + 1; k-- > first;) outline.push_back(twin_of(k));
                    cut_into_triangles(outline, [&](u32 a, u32 b, u32 c) { outward(a, b, c); });
                    continue;
                }
                // A hole in the span: a quad under each grounded step, every corner locked.
                for (u32 k = first; k < last; ++k) {
                    if (!has(k) || !has(k + 1)) continue;
                    const u32 t0 = top_of(k), t1 = top_of(k + 1);
                    out.edge[t0] = out.edge[t1] = 1;
                    const u32 b0 = bottom_at(t0, out.mesh.vertices[t0].position.y - in.skirt, out_of_tile);
                    const u32 b1 = bottom_at(t1, out.mesh.vertices[t1].position.y - in.skirt, out_of_tile);
                    both_ways(t0, b0, b1);
                    both_ways(t0, b1, t1);
                }
            }
        };
        edge(0, 0, 1, 0, Vec3{0.0f, 0.0f, -1.0f}); // z = 0
        edge(0, n, 1, 0, Vec3{0.0f, 0.0f, 1.0f});  // z = far
        edge(0, 0, 0, 1, Vec3{-1.0f, 0.0f, 0.0f}); // x = 0
        edge(n, 0, 0, 1, Vec3{1.0f, 0.0f, 0.0f});  // x = far
    }
    return out;
}

namespace {

// Tells apart the heights two builds were made from (FNV-1a over the bytes).
u64 hash_of(const TileHeights& h) {
    u64 x = 1469598103934665603ull ^ h.samples ^ (u64{h.stride} << 32);
    u32 skirt = 0;
    std::memcpy(&skirt, &h.skirt, sizeof(skirt));
    x = (x ^ skirt) * 1099511628211ull;
    const auto* bytes = reinterpret_cast<const u8*>(h.heights.data());
    for (usize i = 0; i < h.heights.size() * sizeof(float); ++i) {
        x = (x ^ bytes[i]) * 1099511628211ull;
    }
    return x == 0 ? 1 : x; // 0 means "none"
}

} // namespace

TerrainMeshes::TerrainMeshes(render::Renderer* renderer) : m_renderer(renderer) {}

TerrainMeshes::~TerrainMeshes() {
    m_jobs.wait(m_builds);
    m_more.wait();
    if (m_renderer != nullptr) {
        for (const auto& [cell, tile] : m_tiles) {
            if (tile.mesh != render::k_no_mesh) m_renderer->remove_mesh(tile.mesh);
            if (tile.pending != render::k_no_mesh) m_renderer->remove_mesh(tile.pending);
        }
    }
}

render::MeshId TerrainMeshes::mesh(world::CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end() || it->second.mesh == render::k_no_mesh) return render::k_no_mesh;
    if (!m_instead.empty()) {
        const auto instead = m_instead.find(cell);
        if (instead != m_instead.end()) return instead->second;
    }
    return it->second.mesh;
}

void TerrainMeshes::draw_instead(world::CellCoord cell, render::MeshId mesh) {
    if (mesh == render::k_no_mesh) {
        if (m_instead.erase(cell) == 0) return;
    } else {
        m_instead[cell] = mesh;
    }
    m_changed.push_back(cell);
}

bool TerrainMeshes::drawn(world::CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    return it != m_tiles.end() && it->second.drawn && !it->second.gone;
}

std::vector<world::CellCoord> TerrainMeshes::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    return out;
}

void TerrainMeshes::want(world::CellCoord cell, u64 not_before) {
    const auto [it, added] = m_queued.emplace(cell, not_before);
    if (added) {
        m_queue.push_back(cell);
    } else {
        it->second = std::max(it->second, not_before);
    }
}

void TerrainMeshes::drop(world::CellCoord cell, Tile& tile) {
    if (m_renderer != nullptr) {
        if (tile.mesh != render::k_no_mesh) m_renderer->remove_mesh(tile.mesh);
        if (tile.pending != render::k_no_mesh) m_renderer->remove_mesh(tile.pending);
    }
    if (tile.drawn && !tile.gone) {
        m_changed.push_back(cell); // (one let go said so then)
    }
    m_tiles.erase(cell);
    // (m_cells keeps it until check_strides next compacts: every 4,096 tiles gone.)
    if (++m_cells_gone >= 4096 || m_tiles.empty()) {
        m_cells.clear(); // (afresh: one gone and back since was listed twice)
        for (const auto& [held, other] : m_tiles) m_cells.push_back(held);
        m_cells_gone = 0;
        m_check_at = 0;
    }
}

void TerrainMeshes::let_go(world::CellCoord cell, Tile& tile) {
    if (tile.gone) return;
    tile.gone = true;
    if (tile.drawn) m_changed.push_back(cell); // not drawn from now, whenever its mesh is freed
    m_gone.push_back(cell);
}

void TerrainMeshes::came_back(world::CellCoord cell, Tile& tile) {
    if (!tile.gone) return;
    tile.gone = false; // (its place in m_gone is passed over)
    if (tile.drawn) m_changed.push_back(cell);
}

u32 TerrainMeshes::stride(world::CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    return it == m_tiles.end() || it->second.gone ? 0u : it->second.stride;
}

u32 TerrainMeshes::stride_for(world::CellCoord cell, const Tile& tile) const {
    if (!coarse_far || !m_has_camera || !(skirt_depth > 0.0f) || tile.seen == 0) return 1;
    const double x0 = cell.x * world::k_cell_size;
    const double z0 = cell.z * world::k_cell_size;
    const double off_x = std::max({x0 - m_camera.x, m_camera.x - (x0 + world::k_cell_size), 0.0});
    const double off_z = std::max({z0 - m_camera.z, m_camera.z - (z0 + world::k_cell_size), 0.0});
    const double far_off = std::hypot(off_x, off_z);
    // As it is drawn (or about to be): it stays, or gets finer, within the bounds; it gets
    // coarser only well within them (one never built takes what the bounds give).
    const u32 now = tile.waiting ? tile.pending_stride : tile.stride;
    if (far_off < coarse_from * (now == 1 ? k_coarser_from : 1.0)) return 1;
    const double bound = coarse_error * far_off;
    for (u32 k = 3; k-- > 0;) {
        const u32 s = 2u << k;
        const double dev = static_cast<double>(tile.deviation.by[k]);
        if (std::isinf(dev)) continue; // a hole's outline, or samples that do not divide: as it is
        const bool coarser = now != 0 && now < s;
        if (dev <= bound * (coarser ? k_coarser_error : 1.0)) return s;
        // Far enough that vertices this far apart are as near as any need be, however rough it is
        // (k_coarse_spacing: what bounds a big ground's memory). Every 8th sample only by its error.
        if (s <= 4 && s * m_spacing <= k_coarse_spacing * far_off * (coarser ? k_coarser_spacing : 1.0)) return s;
    }
    return 1;
}

void TerrainMeshes::check_stride(world::CellCoord cell, Tile& tile) {
    // (One being built, or queued, is looked at when its turn comes: the look picks its stride.)
    if (tile.gone || tile.in_flight || tile.seen == 0 || m_queued.contains(cell)) return;
    const u32 now = tile.waiting ? tile.pending_stride : tile.stride;
    if (now == 0) return;
    const u32 wanted = stride_for(cell, tile);
    if (wanted == now || wanted == tile.refused) return;
    const u8 way = wanted < now ? 1 : 2;
    if (tile.restride == way) return; // waiting already
    // (One waiting to get coarser that should now be finer, or the other way: listed again;
    // its old place is passed over.)
    tile.restride = way;
    (way == 1 ? m_finer : m_coarser).push_back(cell);
}

void TerrainMeshes::check_strides() {
    if (!m_has_camera || m_cells.empty()) return;
    // The tiles round the camera every frame (those it nears must be fine before it is on them),
    // the rest in turn.
    const world::CellCoord here = world::cell_of(m_camera);
    const i32 near = m_finishing ? 0 : k_check_near;
    for (i32 dz = -near; dz <= near && !m_finishing; ++dz) {
        for (i32 dx = -near; dx <= near; ++dx) {
            const auto t = m_tiles.find({here.x + dx, here.z + dz});
            if (t != m_tiles.end()) check_stride(t->first, t->second);
        }
    }
    const usize most = m_finishing ? m_cells.size() : std::min<usize>(coarse_checks, m_cells.size());
    for (usize k = 0; k < most; ++k) {
        if (m_check_at >= m_cells.size()) m_check_at = 0;
        const world::CellCoord cell = m_cells[m_check_at++];
        const auto t = m_tiles.find(cell);
        if (t != m_tiles.end()) check_stride(cell, t->second);
    }
}

// A tile from one of the lists of those to build finer or coarser, into the queue.
bool TerrainMeshes::take_restride(std::deque<world::CellCoord>& from, u8 way) {
    while (!from.empty()) {
        const world::CellCoord cell = from.front();
        from.pop_front();
        const auto t = m_tiles.find(cell);
        if (t == m_tiles.end() || t->second.restride != way) continue; // gone, taken, or listed the other way since
        t->second.restride = 0;
        if (t->second.gone) continue;
        want(cell);
        return true;
    }
    return false;
}

void TerrainMeshes::start(world::CellCoord cell, Tile& tile, TileHeights heights, u64 hash, u64 ground) {
    tile.wanted = ++m_serial;
    tile.in_flight = true;
    ++m_in_flight;
    JobSystem* const more = m_more.next(more_workers, m_jobs.worker_count());
    JobSystem& jobs = more != nullptr ? *more : m_jobs;
    jobs.submit(more != nullptr ? m_more.group() : m_builds,
                [this, cell, serial = tile.wanted, hash, ground, prepare = m_renderer != nullptr, heights = std::move(heights)] {
        TileSurface surface = tile_surface(heights);
        Result r;
        r.cell = cell;
        r.serial = serial;
        r.hash = hash;
        r.ground = ground;
        r.stride = heights.stride;
        r.triangles = static_cast<u32>(surface.mesh.indices.size() / 3);
        // The ground does not grow (RenderSettings::grow_pixels): it has
        // nothing thin, and what lies just over it (a road, a path) must
        // not sink into a slope that rose more than it did.
        geometry::ClusterMesh mesh = geometry::build_clusters(surface.mesh, surface.edge, geometry::Growing{false, {}});
        // (What the renderer needs of it is made here too, not in a frame: most of handing it over.)
        if (prepare) r.mesh = render::Renderer::prepare_mesh(std::move(mesh));
        const std::lock_guard lock(m_mutex);
        m_done.push_back(std::move(r));
    });
}

void TerrainMeshes::commit(world::CellCoord cell, Tile& tile) {
    if (m_renderer != nullptr && tile.mesh != render::k_no_mesh) {
        // The same ground from more or fewer of its samples (a far tile, for where the camera is
        // now): the voxel world and the shadows keep what they have of it.
        // (Not while another's mesh is drawn in its place, or its ground is gone: no instance
        // goes from the one to the other.)
        if (tile.drawn && !tile.gone && tile.ground != 0 && tile.pending_ground == tile.ground &&
            tile.pending != render::k_no_mesh && !m_instead.contains(cell)) {
            m_renderer->replace_mesh(tile.mesh, tile.pending);
        } else {
            m_renderer->remove_mesh(tile.mesh);
        }
    }
    tile.ground = tile.pending_ground;
    tile.mesh = tile.pending;
    tile.pending = render::k_no_mesh;
    tile.triangles = tile.pending_triangles;
    tile.hash = tile.pending_hash;
    tile.stride = tile.pending_stride;
    tile.drawn = true;
    tile.waiting = false;
    m_changed.push_back(cell);
}

void TerrainMeshes::update(world::Terrain& terrain) {
    // What changed: a changed tile's mesh and its neighbours' (they reach
    // into it; one whose heights snapshot comes out the same is not built).
    const auto now_ms = [this] {
        return clock ? clock()
                     : std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    const double began = now_ms();
    world::TerrainChanges changes = terrain.take_changes();
    m_spacing = terrain.spacing();
    ++m_frame;
    if (terrain.identity() != m_identity) {
        m_identity = terrain.identity();
        changes.all = true;
        for (auto& [cell, tile] : m_tiles) tile.wanted = 0; // builds from the old terrain are not wanted
    }
    m_last_changes = changes;
    if (changes.all) {
        for (const auto& [cell, heights] : terrain.tiles()) want(cell);
        // Those the terrain no longer has are let go now (not when the queue gets to them,
        // behind every tile to build); one let go that it has again is back.
        std::vector<world::CellCoord> held;
        held.reserve(m_tiles.size());
        for (const auto& [cell, tile] : m_tiles) held.push_back(cell);
        for (const world::CellCoord cell : held) {
            Tile& tile = m_tiles.find(cell)->second;
            if (terrain.find(cell) == nullptr) {
                let_go(cell, tile);
            } else {
                came_back(cell, tile);
            }
        }
    } else {
        for (const world::CellCoord c : changes.tiles) {
            // One gone is not drawn from this frame on (its mesh is freed in its turn); one
            // back before that is drawn again as it was.
            if (const auto known = m_tiles.find(c); known != m_tiles.end()) {
                if (terrain.find(c) == nullptr) {
                    let_go(c, known->second);
                } else {
                    came_back(c, known->second);
                }
            }
            // A tile new here waits a few frames with its neighbours, for
            // the tiles arriving after it.
            const bool fresh = !m_tiles.contains(c) && terrain.find(c) != nullptr;
            const u64 not_before = fresh ? m_frame + settle_frames : 0;
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const i64 x = i64{c.x} + dx;
                    const i64 z = i64{c.z} + dz;
                    if (x < std::numeric_limits<i32>::min() || x > std::numeric_limits<i32>::max() ||
                        z < std::numeric_limits<i32>::min() || z > std::numeric_limits<i32>::max()) {
                        continue;
                    }
                    const world::CellCoord n{static_cast<i32>(x), static_cast<i32>(z)};
                    // (One let go is not looked at: there is nothing to build.)
                    const auto held = m_tiles.find(n);
                    if (terrain.find(n) != nullptr || (held != m_tiles.end() && !held->second.gone)) want(n, not_before);
                }
            }
        }
    }

    // Finished builds: uploaded (a few a frame), then drawn once loaded.
    {
        std::vector<Result> done;
        {
            const std::lock_guard lock(m_mutex);
            done.swap(m_done);
        }
        // (A build for the camera's place alone waits behind those of changed ground.)
        for (Result& r : done) {
            const auto t = m_tiles.find(r.cell);
            const bool restride = t != m_tiles.end() && t->second.drawn && r.ground == t->second.ground;
            if (restride) {
                m_arrived.push_back(std::move(r));
            } else {
                m_arrived.insert(m_arrived.begin() + static_cast<std::ptrdiff_t>(m_arrived_changes++), std::move(r));
            }
        }
    }
    u32 taken = 0;
    const double uploads_began = now_ms();
    m_parts_ms.changes = static_cast<float>(uploads_began - began);
    while (!m_arrived.empty() && taken < uploads_per_frame &&
           (taken == 0 || now_ms() - uploads_began < static_cast<double>(upload_ms_per_frame))) {
        Result r = std::move(m_arrived.front());
        m_arrived.pop_front();
        // (One not handed to the renderer below is a mesh to free: free_later.h.)
        const struct Unused {
            Result& result;
            ~Unused() { free_later(std::move(result.mesh)); }
        } unused{r};
        if (m_arrived_changes > 0) --m_arrived_changes;
        --m_in_flight;
        const auto t = m_tiles.find(r.cell);
        if (t == m_tiles.end()) continue; // never: a building tile is not dropped
        Tile& tile = t->second;
        tile.in_flight = false;
        if (r.serial != tile.wanted) continue; // made from heights since replaced
        tile.wanted = 0;
        if (tile.gone) continue; // its ground went while it was built: not handed to the renderer
        ++taken;
        ++m_built;
        render::MeshId id = render::k_no_mesh;
        if (m_renderer != nullptr) {
            id = m_renderer->add_mesh(std::move(r.mesh));
            if (id == render::k_no_mesh) {
                if (!tile.drawn) tile.hash = 0; // nothing drawn: build it again when it next changes
                tile.refused = r.stride;        // (not for the camera's place alone, over and over)
                continue;
            }
        }
        if (tile.pending != render::k_no_mesh && m_renderer != nullptr) m_renderer->remove_mesh(tile.pending);
        tile.pending = id;
        tile.pending_triangles = r.triangles;
        tile.pending_hash = r.hash;
        tile.pending_stride = r.stride;
        tile.pending_ground = r.ground;
        if (!tile.waiting) {
            tile.waiting = true;
            m_waiting.push_back(r.cell);
        }
    }
    const double swaps_began = now_ms();
    m_parts_ms.uploads = static_cast<float>(swaps_began - uploads_began);
    // Uploaded meshes replace the old ones once they can draw, so a tile
    // never blinks out while its new mesh streams in.
    for (usize k = 0; k < m_waiting.size();) {
        const auto t = m_tiles.find(m_waiting[k]);
        const bool gone = t == m_tiles.end() || !t->second.waiting;
        if (!gone && t->second.gone) {
            ++k; // its ground is gone: not swapped in (freed with the tile, or swapped in if the ground is back)
            continue;
        }
        if (!gone && (m_renderer == nullptr || m_renderer->mesh_ready(t->second.pending))) {
            commit(t->first, t->second);
        } else if (!gone) {
            ++k;
            continue;
        }
        m_waiting[k] = m_waiting.back();
        m_waiting.pop_back();
    }

    const double starts_began = now_ms();
    m_parts_ms.swaps = static_cast<float>(starts_began - swaps_began);
    // Their time (start_ms_per_frame), read after each mesh freed and each look, and every 64
    // queue entries passed over.
    const double start_ms = m_finishing ? static_cast<double>(k_loading_start_ms) : static_cast<double>(start_ms_per_frame);
    // Tiles gone: their meshes freed, oldest first, for half the time; the first always. One
    // whose build is still in flight waits for it to come back (behind the others).
    u32 dropped = 0;
    {
        const double drop_ms = start_ms * 0.5;
        bool read_clock = false;
        for (usize listed = m_gone.size(); listed > 0 && dropped < drops_per_frame; --listed) {
            if (read_clock) {
                if (!(now_ms() - starts_began < drop_ms)) break;
                read_clock = false;
            }
            const world::CellCoord cell = m_gone.front();
            m_gone.pop_front();
            const auto t = m_tiles.find(cell);
            if (t == m_tiles.end() || !t->second.gone) continue; // freed already (listed twice), or back
            if (terrain.find(cell) != nullptr) {
                came_back(cell, t->second); // (a whole terrain changed: seen back here first)
                continue;
            }
            if (t->second.in_flight) {
                m_gone.push_back(cell);
                continue;
            }
            drop(cell, t->second);
            ++dropped;
            read_clock = true;
        }
    }
    // Tiles to draw finer or coarser for the camera's place join the queue only while it is
    // short and few of their kind wait for an upload, so a stomp or a brush is never behind
    // more than a few of them: k_restrides_a_frame a frame
    // in play, the finer first, every fourth a coarser one if any waits (those free memory: they
    // must not wait for ever behind a camera that keeps moving).
    check_strides();
    {
        const u32 loading = builds_per_frame > k_per_frame ? builds_per_frame : 0u; // (a loading screen's budgets)
        const u32 most = m_finishing ? std::numeric_limits<u32>::max() : std::max(k_restrides_a_frame, loading);
        const usize arrived_most = m_finishing || loading != 0 ? std::numeric_limits<usize>::max() : usize{k_restrides_arrived};
        for (u32 taken_in = 0; taken_in < most && (m_finishing || m_queue.size() < std::max<usize>(builds_per_frame, 1)) &&
                               m_arrived.size() - m_arrived_changes < arrived_most; ++taken_in) {
            const bool coarser_first = m_finer.empty() || ++m_restride_turn % 4 == 0;
            if (!(coarser_first ? take_restride(m_coarser, 2) || take_restride(m_finer, 1)
                                : take_restride(m_finer, 1) || take_restride(m_coarser, 2))) {
                break;
            }
        }
    }
    // Start builds, oldest wish first; a tile already building waits its
    // turn. Each look takes a heights snapshot (cheap); one that matches
    // what is drawn needs no build.
    u32 started = 0;
    u32 looks = 0;
    const u32 max_looks = builds_per_frame > std::numeric_limits<u32>::max() / 8 ? builds_per_frame
                                                                                 : builds_per_frame * 8;
    // A scan looks at a bounded part of the queue, and ends with the time: once it is up no
    // more tiles are looked at, but for the first (with no time at all, one a frame still comes).
    const usize scan = m_finishing ? m_queue.size() : std::min<usize>(m_queue.size(), 4096);
    bool out_of_time = false;
    bool read_clock = false;
    for (usize looked = 0; looked < scan; ++looked) {
        if (!out_of_time && (read_clock || looked % 64 == 63)) {
            out_of_time = !(now_ms() - starts_began < start_ms);
            read_clock = false;
        }
        // (Those built and waiting for an upload are on no worker: they hold no build's place.)
        const u32 arrived = static_cast<u32>(m_arrived.size());
        const bool can_build = started < builds_per_frame && looks < max_looks && arrived < k_most_arrived &&
                               m_in_flight - std::min(arrived, m_in_flight) < builds_in_flight &&
                               (!out_of_time || looks == 0);
        if (!can_build) break; // (nothing more is passed over: what waits keeps its place)
        const world::CellCoord cell = m_queue.front();
        m_queue.pop_front();
        if (const auto q = m_queued.find(cell); !m_finishing && q != m_queued.end() && q->second > m_frame) {
            m_queue.push_back(cell); // settling
            continue;
        }
        const auto t = m_tiles.find(cell);
        if (terrain.find(cell) == nullptr) {
            // Gone: nothing to build. (Let go here when a whole terrain changed; else it was already.)
            if (t != m_tiles.end()) let_go(cell, t->second);
            m_queued.erase(cell);
            continue;
        }
        if (t == m_tiles.end()) m_cells.push_back(cell);
        Tile& tile = t != m_tiles.end() ? t->second : m_tiles[cell];
        came_back(cell, tile);
        if (tile.in_flight) {
            m_queue.push_back(cell); // still wanted: built after this one
            continue;
        }
        m_queued.erase(cell);
        ++looks;
        read_clock = true;
        TileHeights heights = tile_heights(terrain, cell);
        heights.skirt = skirt_depth;
        const u64 ground = hash_of(heights);
        if (ground != tile.seen) {
            tile.seen = ground;
            tile.deviation = tile_deviation(heights);
            tile.refused = 0;
        }
        // A far tile from every 2nd, 4th or 8th sample (coarse_far): as its heights and the
        // camera's place have it now. Where its edges are steeper than the skirts are deep, a
        // neighbour of another stride would gape past them: deeper there.
        heights.stride = stride_for(cell, tile);
        if (heights.stride == tile.refused && tile.drawn) heights.stride = tile.stride; // (not taken before: as it is)
        // (Twice: between a tile from every 2nd sample and one from every 4th the gap can be
        // half as much again as from every 8th to every one.)
        if (coarse_far && m_has_camera) heights.skirt = std::max(heights.skirt, std::min(tile.deviation.edge * 2.0f, 64.0f));
        const u64 hash = heights.stride == 1 && heights.skirt == skirt_depth ? ground : hash_of(heights);
        if (hash == (tile.waiting ? tile.pending_hash : tile.hash)) continue; // as drawn (or about to be)
        start(cell, tile, std::move(heights), hash, ground);
        ++started;
    }
    m_parts_ms.starts = static_cast<float>(now_ms() - starts_began);
}

void TerrainMeshes::finish(world::Terrain& terrain) {
    const u32 budgets[4] = {builds_per_frame, uploads_per_frame, builds_in_flight, drops_per_frame};
    const float upload_ms = upload_ms_per_frame; // (start_ms_per_frame: not held to while m_finishing)
    builds_per_frame = uploads_per_frame = builds_in_flight = drops_per_frame = std::numeric_limits<u32>::max();
    upload_ms_per_frame = k_loading_upload_ms;
    m_finishing = true;
    world::TerrainChanges taken; // every update's, as last_changes
    for (;;) {
        update(terrain);
        taken.all = taken.all || m_last_changes.all;
        taken.tiles.insert(taken.tiles.end(), m_last_changes.tiles.begin(), m_last_changes.tiles.end());
        // Not drawn yet: with no frames to stream them in, swapped in now.
        for (const world::CellCoord c : m_waiting) {
            const auto t = m_tiles.find(c);
            if (t != m_tiles.end() && t->second.waiting) commit(c, t->second);
        }
        m_waiting.clear();
        if (m_queue.empty() && m_gone.empty() && m_in_flight == 0 && m_arrived.empty() && m_finer.empty() && m_coarser.empty()) break;
        m_jobs.wait(m_builds);
        m_more.wait();
    }
    m_finishing = false;
    m_last_changes = std::move(taken);
    builds_per_frame = budgets[0];
    uploads_per_frame = budgets[1];
    builds_in_flight = budgets[2];
    drops_per_frame = budgets[3];
    upload_ms_per_frame = upload_ms;
}

TerrainMeshStats TerrainMeshes::stats() const {
    TerrainMeshStats s;
    for (const auto& [cell, tile] : m_tiles) {
        s.gone += tile.gone ? 1u : 0u;
        if (tile.gone) continue; // (not drawn, and nothing of it is waited for)
        s.tiles += tile.drawn ? 1u : 0u;
        const bool building = (tile.in_flight || tile.waiting) && !m_queued.contains(cell);
        s.building += building ? 1u : 0u;
        s.waiting += building && !tile.in_flight ? 1u : 0u;
        s.triangles += tile.drawn ? tile.triangles : 0u;
        s.coarse += tile.drawn && tile.stride > 1 ? 1u : 0u;
        s.restriding += tile.restride != 0 ? 1u : 0u;
    }
    s.building += static_cast<u32>(m_queue.size());
    s.built = m_built;
    s.in_flight = m_in_flight;
    s.arrived = static_cast<u32>(m_arrived.size());
    return s;
}

} // namespace giant::editor
