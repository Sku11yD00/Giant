#include "road_meshes.h"

#include "giant/geometry/clusters.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace giant::editor {

namespace {

bool is_road(const world::RecipeStep& s) {
    return s.enabled && s.kind == world::RecipeStepKind::path && s.surface == world::PathSurface::road &&
           s.path.size() >= 2;
}

RoadLook look_of(const world::RecipeStep& s) { return {s.road_color, s.road_roughness, s.road_maps}; }

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}
u64 bits_of(double v) {
    u64 b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}
u64 bits_of(float v) { return bits_of(static_cast<double>(v)); }

world::CellCoord cell_of(double x, double z) {
    return {static_cast<i32>(std::floor(x / world::k_cell_size)), static_cast<i32>(std::floor(z / world::k_cell_size))};
}

} // namespace

geometry::TriangleMesh road_mesh(const std::vector<RoadStrip>& strips, float tiling, float skirt) {
    geometry::TriangleMesh mesh;
    const float per = 1.0f / std::max(tiling, world::k_min_road_tiling);
    for (const RoadStrip& s : strips) {
        const u32 n = s.across;
        if (n < 2 || s.along.size() < 2 || s.points.size() != s.along.size() * n) continue;
        const u32 rows = static_cast<u32>(s.along.size());
        // The top: rows * n, then each row's two wall bottoms (left, right) and two wall tops (the
        // edge points again, with the wall's own normal).
        const u32 top = static_cast<u32>(mesh.vertices.size());
        for (u32 r = 0; r < rows; ++r) {
            for (u32 c = 0; c < n; ++c) {
                geometry::Vertex v;
                v.position = s.points[usize{r} * n + c];
                const float t = static_cast<float>(c) / static_cast<float>(n - 1) * 2.0f - 1.0f; // -1 left, 1 right
                v.uv = {t * s.half[r] * per, s.along[r] * per};
                v.normal = {0.0f, 0.0f, 0.0f};
                mesh.vertices.push_back(v);
            }
        }
        for (u32 r = 0; r + 1 < rows; ++r) {
            for (u32 c = 0; c + 1 < n; ++c) {
                const u32 a = top + r * n + c, b = a + 1, d = a + n, e = d + 1;
                // Facing up whichever way the road runs: the side direction and the way along make
                // the winding (side x along points down when the road runs one way, up the other).
                mesh.indices.insert(mesh.indices.end(), {a, d, b, b, d, e});
            }
        }
        // Normals from the faces (each triangle's area-weighted), then flipped up where the rows'
        // order wound them down (the same whole strip, so one test does).
        float up = 0.0f;
        const usize first_index = mesh.indices.size() - usize{rows - 1} * (n - 1) * 6;
        for (usize k = first_index; k < mesh.indices.size(); k += 3) {
            geometry::Vertex& a = mesh.vertices[mesh.indices[k]];
            geometry::Vertex& b = mesh.vertices[mesh.indices[k + 1]];
            geometry::Vertex& c = mesh.vertices[mesh.indices[k + 2]];
            const Vec3 f = cross(b.position - a.position, c.position - a.position);
            up += f.y;
            a.normal = a.normal + f;
            b.normal = b.normal + f;
            c.normal = c.normal + f;
        }
        if (up < 0.0f) {
            for (usize k = first_index; k < mesh.indices.size(); k += 3) std::swap(mesh.indices[k + 1], mesh.indices[k + 2]);
        }
        const float sign = up < 0.0f ? -1.0f : 1.0f;
        for (u32 k = top; k < mesh.vertices.size(); ++k) {
            const Vec3 nrm = mesh.vertices[k].normal * sign;
            const float len = length(nrm);
            mesh.vertices[k].normal = len > 1e-12f ? nrm * (1.0f / len) : Vec3{0.0f, 1.0f, 0.0f};
        }
        if (!(skirt > 0.0f)) continue;
        // Walls: down from each side, facing out.
        for (const u32 edge : {0u, n - 1}) {
            const float out = edge == 0 ? -1.0f : 1.0f;
            const u32 wall = static_cast<u32>(mesh.vertices.size());
            for (u32 r = 0; r < rows; ++r) {
                const geometry::Vertex& e = mesh.vertices[top + r * n + edge];
                geometry::Vertex hi;
                hi.position = e.position;
                hi.normal = s.side[r] * out;
                hi.uv = e.uv;
                geometry::Vertex lo = hi;
                lo.position.y -= skirt;
                lo.uv.u += out * skirt * per;
                mesh.vertices.push_back(hi);
                mesh.vertices.push_back(lo);
            }
            const usize first_wall = mesh.indices.size();
            for (u32 r = 0; r + 1 < rows; ++r) {
                const u32 a = wall + r * 2, b = a + 1, d = a + 2, e = a + 3;
                mesh.indices.insert(mesh.indices.end(), {a, b, d, d, b, e});
            }
            // Wound to face out (as above: one test for the whole wall).
            const u32 i0 = mesh.indices[first_wall], i1 = mesh.indices[first_wall + 1], i2 = mesh.indices[first_wall + 2];
            const Vec3 f = cross(mesh.vertices[i1].position - mesh.vertices[i0].position,
                                 mesh.vertices[i2].position - mesh.vertices[i0].position);
            if (dot(f, mesh.vertices[i0].normal) < 0.0f) {
                for (usize k = first_wall; k < mesh.indices.size(); k += 3) {
                    std::swap(mesh.indices[k + 1], mesh.indices[k + 2]);
                }
            }
        }
    }
    if (!mesh.indices.empty()) geometry::generate_tangents(mesh);
    return mesh;
}

RoadMeshes::RoadMeshes(render::Renderer* renderer) : m_renderer(renderer) {}

RoadMeshes::~RoadMeshes() {
    m_jobs.wait(m_done);
    if (m_renderer == nullptr) return;
    for (auto& [c, t] : m_tiles) drop(t);
}

void RoadMeshes::drop(Tile& tile) {
    if (m_renderer != nullptr) {
        for (const Drawn& d : tile.drawn) {
            if (d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
        for (const Drawn& d : tile.pending) {
            if (d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
    }
    tile.drawn.clear();
    tile.pending.clear();
    tile.has_pending = false;
}

bool RoadMeshes::same_roads(const world::GroundRecipe& recipe) const {
    usize k = 0;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!is_road(s)) continue;
        if (k >= m_roads.size()) return false;
        const Road& r = m_roads[k++];
        if (r.points != s.path || r.tiling != s.road_tiling || !(r.look == look_of(s))) return false;
    }
    return k == m_roads.size();
}

void RoadMeshes::mark(world::CellCoord cell) {
    const auto t = m_tiles.find(cell);
    if (t != m_tiles.end()) t->second.marked = ++m_marks;
}

void RoadMeshes::follow(const world::GroundRecipe& recipe) {
    std::vector<Road> roads;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!is_road(s)) continue;
        Road r;
        r.points = s.path;
        r.tiling = s.road_tiling;
        r.look = look_of(s);
        r.spline = world::recipe_path_spline(s.path);
        if (r.spline.size() >= 2) roads.push_back(std::move(r));
    }
    // Each piece of each spline goes to the tile its middle is over; consecutive pieces of one
    // road over one tile make a run.
    std::unordered_map<world::CellCoord, std::vector<Run>, world::CellCoordHash> runs;
    for (u32 r = 0; r < roads.size(); ++r) {
        const std::vector<world::RecipePathSample>& sp = roads[r].spline;
        for (u32 i = 0; i + 1 < sp.size(); ++i) {
            const world::CellCoord c = cell_of(0.5 * (sp[i].x + sp[i + 1].x), 0.5 * (sp[i].z + sp[i + 1].z));
            std::vector<Run>& list = runs[c];
            if (!list.empty() && list.back().road == r && list.back().last + 1 == i) {
                list.back().last = i;
            } else {
                list.push_back({r, i, i});
            }
        }
    }
    m_roads = std::move(roads);
    // Tiles no longer under a road: their meshes go at once.
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        if (runs.count(it->first) == 0) {
            if (!it->second.drawn.empty() || it->second.has_pending) m_changed.push_back(it->first);
            drop(it->second);
            it = m_tiles.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& [c, list] : runs) {
        u64 key = 0x7a11u;
        for (const Run& run : list) {
            const Road& road = m_roads[run.road];
            key = mix(key, run.road);
            key = mix(key, bits_of(road.tiling));
            for (u32 i = run.first; i <= run.last + 1; ++i) {
                const world::RecipePathSample& q = road.spline[i];
                key = mix(mix(mix(mix(key, bits_of(q.x)), bits_of(q.z)), bits_of(q.width)), bits_of(q.along));
            }
        }
        Tile& tile = m_tiles[c];
        tile.runs = std::move(list);
        if (tile.key != key || (tile.drawn.empty() && !tile.has_pending && tile.marked == 0 && tile.started == 0)) {
            tile.key = key;
            tile.marked = ++m_marks;
            continue;
        }
        // The same stretches: only their looks may have changed (taken as drawn, no new mesh).
        bool looks = false;
        for (std::vector<Drawn>* list_of : {&tile.drawn, &tile.pending}) {
            for (Drawn& d : *list_of) {
                if (d.road < m_roads.size() && !(d.look == m_roads[d.road].look)) {
                    d.look = m_roads[d.road].look;
                    looks = true;
                }
            }
        }
        if (looks) m_changed.push_back(c);
    }
}

std::vector<RoadStrip> RoadMeshes::strips_of(const world::Terrain& terrain, world::CellCoord cell, const Run& run) const {
    std::vector<RoadStrip> out;
    const Road& road = m_roads[run.road];
    const std::vector<world::RecipePathSample>& sp = road.spline;
    float widest = 0.0f;
    for (u32 i = run.first; i <= run.last + 1; ++i) widest = std::max(widest, sp[i].width);
    // Points across about a ground sample apart (the ground's crown and its triangles followed).
    const double spacing = std::max(terrain.spacing(), 0.25);
    u32 across = static_cast<u32>(std::ceil(static_cast<double>(widest) / spacing)) + 1;
    across = std::clamp<u32>(across | 1u, 3u, 33u);
    const double ox = cell.x * world::k_cell_size, oz = cell.z * world::k_cell_size;
    RoadStrip strip;
    strip.across = across;
    const auto close = [&] {
        if (strip.along.size() >= 2) out.push_back(std::move(strip));
        strip = RoadStrip{};
        strip.across = across;
    };
    std::vector<Vec3> row(across);
    for (u32 i = run.first; i <= run.last + 1; ++i) {
        // The way along at the sample (from its neighbours), and across it to the right.
        const u32 a = i > 0 ? i - 1 : i, b = i + 1 < sp.size() ? i + 1 : i;
        double dx = sp[b].x - sp[a].x, dz = sp[b].z - sp[a].z;
        const double len = std::sqrt(dx * dx + dz * dz);
        if (!(len > 1e-9)) {
            close();
            continue;
        }
        dx /= len;
        dz /= len;
        const double sx = -dz, sz = dx; // across: the right of the way along (looking down +y)
        const double half = 0.5 * static_cast<double>(sp[i].width);
        bool whole = true;
        for (u32 c = 0; c < across; ++c) {
            const double t = static_cast<double>(c) / static_cast<double>(across - 1) * 2.0 - 1.0;
            const double x = sp[i].x + sx * t * half, z = sp[i].z + sz * t * half;
            const std::optional<double> h = terrain.height_at(x, z);
            if (!h) {
                whole = false;
                break;
            }
            row[c] = {static_cast<float>(x - ox), static_cast<float>(*h + k_lift), static_cast<float>(z - oz)};
        }
        if (!whole) {
            close(); // (no ground under it: the road breaks there)
            continue;
        }
        strip.points.insert(strip.points.end(), row.begin(), row.end());
        strip.along.push_back(static_cast<float>(sp[i].along));
        strip.half.push_back(static_cast<float>(half));
        strip.side.push_back({static_cast<float>(sx), 0.0f, static_cast<float>(sz)});
    }
    close();
    return out;
}

void RoadMeshes::take_made() {
    if (m_job == nullptr || !m_done.done()) return;
    const std::shared_ptr<Job> job = std::move(m_job);
    m_job = nullptr;
    for (Job::Item& item : job->items) {
        const auto t = m_tiles.find(item.cell);
        if (t == m_tiles.end() || t->second.started != item.mark) {
            continue; // (gone, or marked again since: made again)
        }
        Tile& tile = t->second;
        for (const Drawn& d : tile.pending) {
            if (m_renderer != nullptr && d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
        tile.pending.clear();
        for (usize k = 0; k < item.roads.size(); ++k) {
            Drawn d;
            d.road = item.roads[k];
            d.look = item.roads[k] < m_roads.size() ? m_roads[item.roads[k]].look : RoadLook{};
            d.triangles = item.triangles[k];
            if (item.prepared[k] == nullptr || d.triangles == 0) continue;
            if (m_renderer != nullptr) {
                d.mesh = m_renderer->add_mesh(std::move(item.prepared[k]));
                if (d.mesh == render::k_no_mesh) continue;
            }
            tile.pending.push_back(std::move(d));
        }
        tile.has_pending = true;
        tile.started = 0;
        ++m_built;
    }
}

void RoadMeshes::swap_ready() {
    for (auto& [c, tile] : m_tiles) {
        if (!tile.has_pending) continue;
        bool ready = true;
        for (const Drawn& d : tile.pending) {
            if (m_renderer != nullptr && !m_renderer->mesh_ready(d.mesh)) ready = false;
        }
        if (!ready) continue;
        for (const Drawn& d : tile.drawn) {
            if (m_renderer != nullptr && d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
        tile.drawn = std::move(tile.pending);
        tile.pending.clear();
        tile.has_pending = false;
        m_changed.push_back(c);
    }
}

void RoadMeshes::start(const world::Terrain& terrain) {
    if (m_job != nullptr) return;
    // The oldest marks first (a road dragged across many tiles fills in from where it began).
    std::vector<std::pair<u64, world::CellCoord>> marked;
    for (const auto& [c, tile] : m_tiles) {
        if (tile.marked != 0) marked.emplace_back(tile.marked, c);
    }
    if (marked.empty()) return;
    const usize most = std::min<usize>({marked.size(), starts_per_frame, k_batch});
    std::partial_sort(marked.begin(), marked.begin() + static_cast<std::ptrdiff_t>(most), marked.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
    auto job = std::make_shared<Job>();
    const auto began = std::chrono::steady_clock::now();
    for (usize k = 0; k < most; ++k) {
        if (k > 0 && std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - began).count() >
                         start_ms_per_frame) {
            break;
        }
        const world::CellCoord c = marked[k].second;
        Tile& tile = m_tiles[c];
        Job::Item item;
        item.cell = c;
        item.mark = tile.marked;
        for (const Run& run : tile.runs) {
            // Runs of one road go into one mesh.
            const auto at = std::find(item.roads.begin(), item.roads.end(), run.road);
            usize slot = static_cast<usize>(at - item.roads.begin());
            if (at == item.roads.end()) {
                item.roads.push_back(run.road);
                item.strips.emplace_back();
                item.tiling.push_back(m_roads[run.road].tiling);
            }
            std::vector<RoadStrip> s = strips_of(terrain, c, run);
            for (RoadStrip& one : s) item.strips[slot].push_back(std::move(one));
        }
        tile.started = tile.marked;
        tile.marked = 0;
        job->items.push_back(std::move(item));
    }
    m_job = job;
    m_jobs.submit(m_done, [job] {
        for (Job::Item& item : job->items) {
            item.prepared.resize(item.roads.size());
            item.triangles.assign(item.roads.size(), 0);
            for (usize k = 0; k < item.roads.size(); ++k) {
                const geometry::TriangleMesh mesh = road_mesh(item.strips[k], item.tiling[k], k_skirt);
                if (mesh.indices.empty()) continue;
                item.triangles[k] = static_cast<u32>(mesh.indices.size() / 3);
                item.prepared[k] =
                    render::Renderer::prepare_mesh(geometry::build_clusters(mesh, {}, geometry::Growing{false, {}}));
            }
            item.strips.clear();
        }
    });
}

void RoadMeshes::update(const world::Terrain& terrain, const world::GroundRecipe& recipe,
                        const world::TerrainChanges& changed) {
    if (!same_roads(recipe)) follow(recipe);
    if (!m_tiles.empty()) {
        if (changed.all) {
            for (auto& [c, tile] : m_tiles) tile.marked = ++m_marks;
        } else {
            // A road reads the ground up to half its width (at most 32 m) past its tile: the
            // neighbours' changes count too.
            for (const world::CellCoord c : changed.tiles) {
                for (i32 dz = -1; dz <= 1; ++dz) {
                    for (i32 dx = -1; dx <= 1; ++dx) mark({c.x + dx, c.z + dz});
                }
            }
        }
    }
    take_made();
    swap_ready();
    start(terrain);
}

void RoadMeshes::finish(const world::Terrain& terrain, const world::GroundRecipe& recipe) {
    update(terrain, recipe, {});
    for (;;) {
        m_jobs.wait(m_done);
        take_made();
        swap_ready();
        start(terrain);
        bool busy = m_job != nullptr;
        for (const auto& [c, tile] : m_tiles) busy = busy || tile.marked != 0 || tile.has_pending;
        if (!busy) return;
        if (m_job == nullptr) {
            // Only uploads waiting to be able to draw: nothing more a wait here can do (the
            // renderer loads them over frames).
            bool marked = false;
            for (const auto& [c, tile] : m_tiles) marked = marked || tile.marked != 0;
            if (!marked) return;
        }
    }
}

void RoadMeshes::pieces(world::CellCoord cell, std::vector<Piece>& out) const {
    const auto t = m_tiles.find(cell);
    if (t == m_tiles.end()) return;
    for (const Drawn& d : t->second.drawn) {
        if (m_renderer != nullptr && d.mesh == render::k_no_mesh) continue;
        out.push_back({d.mesh, &d.look});
    }
}

std::vector<world::CellCoord> RoadMeshes::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    return out;
}

RoadMeshStats RoadMeshes::stats() const {
    RoadMeshStats s;
    s.built = m_built;
    for (const auto& [c, tile] : m_tiles) {
        ++s.tiles;
        if (tile.marked != 0 || tile.started != 0 || tile.has_pending) ++s.waiting;
        for (const Drawn& d : tile.drawn) {
            ++s.meshes;
            s.triangles += d.triangles;
        }
    }
    return s;
}

} // namespace giant::editor
