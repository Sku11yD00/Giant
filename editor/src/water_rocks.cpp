#include "water_rocks.h"

#include <chrono>
#include <cmath>
#include <limits>

namespace giant::editor {

namespace {

constexpr double k_grid = 64.0;          // metres: the squares the bodies' parts are found by
constexpr double k_grid_most = 4096.0;   // squares a part may cover (more: looked at anywhere)

// A built-in shape's box (its own, before its transform).
constexpr Vec3 k_unit_lo{-0.5f, -0.5f, -0.5f};
constexpr Vec3 k_unit_hi{0.5f, 0.5f, 0.5f};

// The box of `shape` (a mesh: its file's; none for the rest): false when it has none.
bool box_of(world::Shape shape, const MeshLibrary::Mesh* mesh, Vec3& lo, Vec3& hi, bool& round) {
    if (shape == world::Shape::mesh) {
        if (mesh == nullptr || !(mesh->box_min.x <= mesh->box_max.x)) return false;
        lo = mesh->box_min;
        hi = mesh->box_max;
        round = true;
        return true;
    }
    if (shape == world::Shape::cube || shape == world::Shape::sphere) {
        lo = k_unit_lo;
        hi = k_unit_hi;
        round = shape == world::Shape::sphere;
        return true;
    }
    return false;
}

i64 square(double v) { return static_cast<i64>(std::floor(v / k_grid)); }
u64 square_key(i64 x, i64 z) { return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u32>(z); }

bool overlaps(const std::array<double, 4>& a, double x0, double z0, double x1, double z1) {
    return x1 >= a[0] && x0 <= a[2] && z1 >= a[1] && z0 <= a[3];
}

// The obstacle a thing with box (lo, hi) under `t` makes in the water `here_at` finds.
template <typename Here>
std::optional<world::WaterObstacle> shape_obstacle(const Vec3& lo, const Vec3& hi, const world::Transform& t,
                                                   bool round, const Here& here_at) {
    // Its box's half sizes along its own axes, sized, and those axes turned.
    const double h[3] = {0.5 * (hi.x - lo.x) * std::fabs(t.scale.x), 0.5 * (hi.y - lo.y) * std::fabs(t.scale.y),
                         0.5 * (hi.z - lo.z) * std::fabs(t.scale.z)};
    const Vec3 mid_local{0.5f * (lo.x + hi.x) * t.scale.x, 0.5f * (lo.y + hi.y) * t.scale.y,
                         0.5f * (lo.z + hi.z) * t.scale.z};
    const Vec3 mid_turned = rotate(t.rotation, mid_local);
    const Vec3 axis[3] = {rotate(t.rotation, Vec3{1.0f, 0.0f, 0.0f}), rotate(t.rotation, Vec3{0.0f, 1.0f, 0.0f}),
                          rotate(t.rotation, Vec3{0.0f, 0.0f, 1.0f})};
    const double cx = t.position.x + mid_turned.x, cy = t.position.y + mid_turned.y, cz = t.position.z + mid_turned.z;
    // How high it reaches over and under its middle, and its shadow's area seen from above
    // (a box's: each pair of faces as much as it faces up).
    double hy = 0.0;
    for (int i = 0; i < 3; ++i) hy += std::fabs(axis[i].y) * h[i];
    const double shadow = 4.0 * (h[1] * h[2] * std::fabs(axis[0].y) + h[0] * h[2] * std::fabs(axis[1].y) +
                                 h[0] * h[1] * std::fabs(axis[2].y));
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz) || !std::isfinite(hy) ||
        !std::isfinite(shadow)) {
        return std::nullopt;
    }
    const std::optional<world::WaterHere> here = here_at(cx, cz);
    if (!here) return std::nullopt;
    const double level = here->level;
    if (!(cy - hy < level)) return std::nullopt; // over the water (on a bank, or above it)
    // Its widest across: a circle of its shadow's area (an ellipsoid's shadow: pi/4 of its box's).
    const double widest = std::sqrt(shadow * (round ? 0.25 : 1.0 / 3.14159265358979));
    world::WaterObstacle o;
    o.x = cx;
    o.z = cz;
    o.level = here->level;
    o.flow_x = here->flow_x;
    o.flow_z = here->flow_z;
    if (cy + hy < level) {
        // Covered: felt while its top is near enough the surface.
        o.covered = static_cast<float>(level - (cy + hy));
        o.radius = static_cast<float>(widest);
        if (!(o.covered <= world::k_obstacle_covered * widest)) return std::nullopt;
    } else if (round && hy > 0.0) {
        // An ellipsoid's width where the surface cuts it.
        const double up = (level - cy) / hy;
        o.radius = static_cast<float>(widest * std::sqrt(std::max(1.0 - up * up, 0.0)));
    } else {
        o.radius = static_cast<float>(widest);
    }
    if (!(o.radius >= WaterRocks::k_least_radius) || !(o.radius <= WaterRocks::k_most_radius)) return std::nullopt;
    return o;
}

} // namespace

std::optional<world::WaterObstacle> WaterRocks::obstacle_of(std::span<const world::Water> water, const Vec3& box_min,
                                                            const Vec3& box_max, const world::Transform& t,
                                                            bool round) {
    return shape_obstacle(box_min, box_max, t, round, [&](double x, double z) { return world::water_at(water, x, z); });
}

std::optional<world::WaterObstacle> WaterRocks::obstacle(const Vec3& lo, const Vec3& hi, const world::Transform& t,
                                                         bool round) const {
    // (No part's box near its place: no water.)
    const float reach = std::max({std::fabs(lo.x), std::fabs(lo.y), std::fabs(lo.z), std::fabs(hi.x),
                                  std::fabs(hi.y), std::fabs(hi.z)}) *
                        std::max({std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)}) * 1.7321f;
    if (!std::isfinite(reach) || !std::isfinite(t.position.x) || !std::isfinite(t.position.z)) return std::nullopt;
    if (!near_water(t.position.x - reach, t.position.z - reach, t.position.x + reach, t.position.z + reach)) {
        return std::nullopt;
    }
    return shape_obstacle(lo, hi, t, round, [&](double x, double z) { return water_here(x, z); });
}

std::optional<world::WaterHere> WaterRocks::water_here(double x, double z) const {
    if (!std::isfinite(x) || !std::isfinite(z)) return std::nullopt;
    // Each body's nearest part reaching the point, then the highest surface (world::water_at's).
    struct Found {
        u32 water;
        double nearness;
        world::WaterHere here;
    };
    std::array<Found, 8> found{};
    usize count = 0;
    std::optional<world::WaterHere> best;
    const auto offer = [&](u32 n) {
        const Part& p = m_parts[n];
        if (x < p.x0 || x > p.x1 || z < p.z0 || z > p.z1) return;
        double nearness = 0.0;
        const std::optional<world::WaterHere> h = world::water_part_at(m_water[p.water], p.segment, x, z, nearness);
        if (!h) return;
        for (usize i = 0; i < count; ++i) {
            if (found[i].water != p.water) continue;
            if (nearness < found[i].nearness) found[i] = {p.water, nearness, *h};
            return;
        }
        if (count < found.size()) {
            found[count++] = {p.water, nearness, *h};
        } else if (!best || h->level > best->level) {
            best = h; // (more bodies over one point than kept: each part on its own)
        }
    };
    for (const u32 n : m_everywhere) offer(n);
    const auto at = m_grid.find(square_key(square(x), square(z)));
    if (at != m_grid.end()) {
        for (const u32 n : at->second) offer(n);
    }
    for (usize i = 0; i < count; ++i) {
        if (!best || found[i].here.level > best->level) best = found[i].here;
    }
    return best;
}

bool WaterRocks::take_water(const world::Scene& scene, std::vector<std::array<double, 4>>& changed) {
    if (std::ranges::equal(scene.water, m_water, world::same_but_giants)) return false;
    constexpr double far = 1.0e12;
    const auto bounds = [&](const world::Water& w) {
        std::array<double, 4> b{-far, -far, far, far};
        if (w.kind == world::WaterKind::sea || !world::water_bounds(w, b[0], b[1], b[2], b[3])) {
            b = {-far, -far, far, far};
        }
        return b;
    };
    // What changed: bodies not found the same by name, before and after.
    const auto same_in = [](const std::vector<world::Water>& list, const world::Water& w) {
        for (const world::Water& o : list) {
            if (o.name == w.name) return world::same_but_giants(o, w);
        }
        return false;
    };
    for (const world::Water& w : m_water) {
        if (!same_in(scene.water, w)) changed.push_back(bounds(w));
    }
    for (const world::Water& w : scene.water) {
        if (!same_in(m_water, w)) changed.push_back(bounds(w));
    }
    m_water = scene.water;
    m_parts.clear();
    m_everywhere.clear();
    m_grid.clear();
    for (usize i = 0; i < m_water.size(); ++i) {
        const world::Water& w = m_water[i];
        if (!w.visible) continue;
        const auto add = [&](u32 segment, double x0, double z0, double x1, double z1, bool anywhere) {
            const u32 n = static_cast<u32>(m_parts.size());
            m_parts.push_back({static_cast<u32>(i), segment, x0, z0, x1, z1});
            if (anywhere || !std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(z0) || !std::isfinite(z1)) {
                m_everywhere.push_back(n);
                return;
            }
            const i64 sx0 = square(x0), sz0 = square(z0), sx1 = square(x1), sz1 = square(z1);
            if (static_cast<double>(sx1 - sx0 + 1) * static_cast<double>(sz1 - sz0 + 1) > k_grid_most) {
                m_everywhere.push_back(n);
                return;
            }
            for (i64 sz = sz0; sz <= sz1; ++sz) {
                for (i64 sx = sx0; sx <= sx1; ++sx) m_grid[square_key(sx, sz)].push_back(n);
            }
        };
        if (w.kind == world::WaterKind::sea) {
            add(0, -far, -far, far, far, true);
        } else if (w.kind == world::WaterKind::lake) {
            double x0, z0, x1, z1;
            if (world::water_bounds(w, x0, z0, x1, z1)) add(0, x0, z0, x1, z1, false);
        } else {
            for (usize s = 0; s + 1 < w.path.size(); ++s) {
                const world::RiverPoint& a = w.path[s];
                const world::RiverPoint& b = w.path[s + 1];
                const double half = 0.5 * std::max(a.width, b.width);
                add(static_cast<u32>(s), std::min(a.x, b.x) - half, std::min(a.z, b.z) - half,
                    std::max(a.x, b.x) + half, std::max(a.z, b.z) + half, false);
            }
        }
    }
    return true;
}

bool WaterRocks::near_water(double x0, double z0, double x1, double z1) const {
    if (!m_everywhere.empty()) return true;
    const i64 sx0 = square(x0), sz0 = square(z0), sx1 = square(x1), sz1 = square(z1);
    for (i64 sz = sz0; sz <= sz1; ++sz) {
        for (i64 sx = sx0; sx <= sx1; ++sx) {
            const auto at = m_grid.find(square_key(sx, sz));
            if (at == m_grid.end()) continue;
            for (const u32 n : at->second) {
                const Part& p = m_parts[n];
                if (x1 >= p.x0 && x0 <= p.x1 && z1 >= p.z0 && z0 <= p.z1) return true;
            }
        }
    }
    return false;
}

const WaterRocks::Items& WaterRocks::items_of(const std::shared_ptr<const std::vector<world::ScatterLayer>>& layers,
                                              const MeshLibrary* meshes) {
    Items& it = m_items[layers.get()];
    it.seen = m_frame;
    if (it.layers == layers) return it;
    it.layers = layers;
    fill(it, meshes);
    return it;
}

void WaterRocks::fill(Items& it, const MeshLibrary* meshes) {
    const std::vector<world::ScatterLayer>& layers = *it.layers;
    it.boxes.clear();
    it.boxes.resize(layers.size());
    for (usize l = 0; l < layers.size(); ++l) {
        const world::ScatterLayer& layer = layers[l];
        it.boxes[l].resize(layer.items.size());
        for (usize i = 0; i < layer.items.size(); ++i) {
            const world::ScatterItem& item = layer.items[i];
            if (item.tree) continue; // (its box is its crown)
            const MeshLibrary::Mesh* mesh = item.shape == world::Shape::mesh && meshes != nullptr
                                                ? meshes->find_normalized(MeshLibrary::normalize(item.mesh))
                                                : nullptr;
            ItemBox& b = it.boxes[l][i];
            if (!box_of(item.shape, mesh, b.lo, b.hi, b.round)) continue;
            // (Too small to part the water even at its biggest: grass, pebbles.)
            const float most = std::max(b.hi.x - b.lo.x, b.hi.z - b.lo.z) * 0.5f * std::max(item.scale_max, item.scale_min);
            b.rock = most >= k_least_radius;
        }
    }
}

void WaterRocks::update(const world::Scene& scene, u64 water_version, const MeshLibrary* meshes,
                        const ScatterPlacer* placer, const DVec3& camera) {
    const auto started = std::chrono::steady_clock::now();
    ++m_frame;
    const auto took = [&] {
        m_stats.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
    };
    if (!m_settings.on) {
        if (m_ranked_once || !m_water.empty()) {
            const Settings keep = m_settings;
            const u64 rankings = m_rankings, looks = m_looks;
            *this = WaterRocks{};
            m_settings = keep;
            m_rankings = rankings;
            m_looks = looks;
            m_frame = 1;
        }
        m_stats = {};
        took();
        return;
    }
    bool changed = !m_ranked_once;
    m_stats.cells_waiting = 0;
    m_stats.things_waiting = 0;
    // The water: its bodies compared only when the drawn water changed (its version), what lay near
    // a body that changed worked out again.
    std::vector<std::array<double, 4>> moved_water;
    if (water_version != m_water_version) {
        m_water_version = water_version;
        if (take_water(scene, moved_water)) changed = true;
    }
    const u64 mesh_version = meshes != nullptr ? meshes->version() : 0;
    const bool meshes_changed = mesh_version != m_mesh_version;
    m_items_changed.clear();
    if (meshes_changed) {
        // (Its version moves with every mesh loaded: only layer lists whose rocks' boxes changed redone.)
        m_mesh_version = mesh_version;
        for (auto& [key, it] : m_items) {
            const std::vector<std::vector<ItemBox>> was = it.boxes;
            fill(it, meshes);
            bool same = was.size() == it.boxes.size();
            for (usize l = 0; same && l < was.size(); ++l) {
                same = was[l].size() == it.boxes[l].size();
                for (usize i = 0; same && i < was[l].size(); ++i) {
                    const ItemBox& a = was[l][i];
                    const ItemBox& b = it.boxes[l][i];
                    same = a.rock == b.rock && a.round == b.round && a.lo == b.lo && a.hi == b.hi;
                }
            }
            if (!same) m_items_changed.push_back(key);
        }
    }
    const auto near_moved = [&](double x0, double z0, double x1, double z1) {
        for (const std::array<double, 4>& b : moved_water) {
            if (overlaps(b, x0, z0, x1, z1)) return true;
        }
        return false;
    };
    const double margin = 2.0 * k_most_radius;
    usize budget = k_looks_per_frame; // things worked out this frame
    // The scene's fixed things, each worked out again only when it changed (kept by its place in
    // the list, and by its id across a change of the list: nothing allocated or looked up for one
    // that stayed put).
    const std::vector<world::Entity>& entities = scene.entities();
    if (scene.identity() != m_list_identity || scene.list_edits() != m_list_edits ||
        m_things.size() != entities.size()) {
        std::unordered_map<world::EntityId, Thing> was;
        if (scene.identity() == m_list_identity) {
            for (Thing& t : m_things) {
                if (t.looked != 0) was.emplace(t.id, std::move(t));
            }
        }
        m_list_identity = scene.identity();
        m_list_edits = scene.list_edits();
        m_things.assign(entities.size(), Thing{});
        for (usize i = 0; i < entities.size(); ++i) {
            const auto at = was.find(entities[i].id);
            if (at != was.end()) m_things[i] = std::move(at->second);
        }
        changed = true; // (one gone: ranked again)
    }
    for (usize i = 0; i < entities.size(); ++i) {
        const world::Entity& e = entities[i];
        Thing& k = m_things[i];
        // (Hidden, moving or not a solid shape now: none.)
        if (!e.visible || e.body != world::BodyKind::fixed || e.person != 0 ||
            (e.shape != world::Shape::mesh && e.shape != world::Shape::cube && e.shape != world::Shape::sphere)) {
            if (k.looked != 0) {
                changed = changed || k.has;
                k = Thing{};
            }
            continue;
        }
        const bool is_mesh = e.shape == world::Shape::mesh;
        // (Meshes loaded since: one whose mesh or its box changed worked out again.)
        bool mesh_moved = false;
        if (is_mesh && meshes_changed && k.looked != 0 && k.mesh_name == e.mesh && meshes != nullptr) {
            const MeshLibrary::Mesh* now = meshes->find_normalized(k.mesh_key);
            mesh_moved = now != k.mesh || (now != nullptr && (!(now->box_min == k.box_lo) || !(now->box_max == k.box_hi)));
        }
        // (A mesh not loaded yet: looked for again now and then; any mesh loaded again: worked out again.)
        const bool waiting = is_mesh && k.mesh == nullptr && meshes != nullptr && (m_frame - k.looked) >= 30;
        const bool water_moved_here =
            !moved_water.empty() && near_moved(e.transform.position.x - margin, e.transform.position.z - margin,
                                               e.transform.position.x + margin, e.transform.position.z + margin);
        if (k.stale || k.looked == 0 || k.id != e.id || !(k.transform == e.transform) || k.shape != e.shape ||
            (is_mesh && k.mesh_name != e.mesh) || mesh_moved || waiting || water_moved_here) {
            // (No room left this frame: its old one kept, worked out on a later one.)
            if (budget == 0) {
                k.stale = true;
                ++m_stats.things_waiting;
                continue;
            }
            --budget;
            k.stale = false;
            k.id = e.id;
            k.transform = e.transform;
            k.shape = e.shape;
            if (!is_mesh) {
                k.mesh_name.clear();
                k.mesh_key.clear();
            } else if (k.mesh_name != e.mesh || k.mesh_key.empty()) {
                k.mesh_name = e.mesh;
                k.mesh_key = MeshLibrary::normalize(e.mesh);
            }
            k.mesh = is_mesh && meshes != nullptr ? meshes->find_normalized(k.mesh_key) : nullptr;
            if (k.mesh != nullptr) {
                k.box_lo = k.mesh->box_min;
                k.box_hi = k.mesh->box_max;
            }
            k.looked = m_frame;
            const bool had = k.has;
            k.has = false;
            ++m_looks;
            Vec3 lo, hi;
            bool round = false;
            if (box_of(e.shape, k.mesh, lo, hi, round)) {
                if (std::optional<world::WaterObstacle> o = obstacle(lo, hi, e.transform, round)) {
                    k.obstacle = *o;
                    k.has = true;
                }
            }
            changed = changed || had || k.has;
        }
    }
    // The scatter's items placed near the camera: each cell's kept until it is placed again (or a
    // body near it or a mesh changes), looked through within k_looks_per_frame (with the entities) a frame,
    // the nearest cells first, what it had standing till then.
    if (placer != nullptr && !m_parts.empty()) {
        const world::CellCoord lo = world::cell_of({camera.x - k_reach, 0.0, camera.z - k_reach});
        const world::CellCoord hi = world::cell_of({camera.x + k_reach, 0.0, camera.z + k_reach});
        struct Waiting {
            double distance;
            world::CellCoord coord;
            const ScatterPlacer::Cell* cell;
        };
        std::vector<Waiting> waiting; // (a few cells: placed ones near water, changed)
        for (i32 cz = lo.z; cz <= hi.z; ++cz) {
            for (i32 cx = lo.x; cx <= hi.x; ++cx) {
                const world::CellCoord coord{cx, cz};
                const ScatterPlacer::Cell* cell = placer->find(coord);
                if (cell == nullptr || cell->layers == nullptr) continue;
                // (No part's ground near the cell: nothing in it.)
                const double x0 = cx * world::k_cell_size, z0 = cz * world::k_cell_size;
                const double x1 = x0 + world::k_cell_size, z1 = z0 + world::k_cell_size;
                if (!near_water(x0 - k_most_radius, z0 - k_most_radius, x1 + k_most_radius, z1 + k_most_radius)) {
                    continue;
                }
                CellRocks& kept = m_cells[coord];
                kept.seen = m_frame;
                const bool items_moved = std::find(m_items_changed.begin(), m_items_changed.end(),
                                                   static_cast<const void*>(cell->layers.get())) != m_items_changed.end();
                if (items_moved ||
                    (!moved_water.empty() && near_moved(x0 - margin, z0 - margin, x1 + margin, z1 + margin))) {
                    kept.serial = 0; // (looked through again)
                    kept.building = 0;
                }
                if (kept.serial == cell->serial) continue;
                if (kept.building != cell->serial) {
                    kept.building = cell->serial;
                    kept.next = 0;
                    kept.made.clear();
                }
                const double mx = 0.5 * (x0 + x1) - camera.x, mz = 0.5 * (z0 + z1) - camera.z;
                waiting.push_back({mx * mx + mz * mz, coord, cell});
            }
        }
        std::sort(waiting.begin(), waiting.end(),
                  [](const Waiting& a, const Waiting& b) { return a.distance < b.distance; });
        for (const Waiting& w : waiting) {
            CellRocks& kept = m_cells[w.coord];
            if (budget == 0) {
                ++m_stats.cells_waiting;
                continue;
            }
            const Items& items = items_of(w.cell->layers, meshes);
            const std::vector<world::ScatterPoint>& points = w.cell->points;
            const usize end = std::min(points.size(), kept.next + budget);
            for (usize n = kept.next; n < end; ++n) {
                const world::ScatterPoint& p = points[n];
                if (p.layer >= items.boxes.size() || p.item >= items.boxes[p.layer].size()) continue;
                const ItemBox& box = items.boxes[p.layer][p.item];
                if (!box.rock) continue;
                ++m_looks;
                if (std::optional<world::WaterObstacle> o = obstacle(box.lo, box.hi, p.transform, box.round)) {
                    kept.made.push_back(*o);
                }
            }
            budget -= end - kept.next;
            kept.next = end;
            if (kept.next >= points.size()) {
                kept.obstacles.swap(kept.made);
                kept.made.clear();
                kept.serial = kept.building;
                kept.building = 0;
                m_cells_in = true; // (ranked within a few frames: cells come in one after another)
            } else {
                ++m_stats.cells_waiting;
            }
        }
        if (std::erase_if(m_cells, [&](const auto& kv) { return kv.second.seen != m_frame; }) > 0) changed = true;
        std::erase_if(m_items, [&](const auto& kv) { return m_frame - kv.second.seen > 600; });
    } else if (!m_cells.empty()) {
        m_cells.clear();
        changed = true;
    }
    // Ranked again when anything changed or the camera has come a few metres (the nearest few
    // hardly change their order over that: nothing done for what stayed put).
    if (changed || std::hypot(camera.x - m_ranked_at.x, camera.z - m_ranked_at.z) > k_rank_move ||
        (m_cells_in && m_frame - m_ranked_frame >= k_rank_frames)) {
        rank(camera);
    }
    took();
}

void WaterRocks::rank(const DVec3& camera) {
    m_ranked_once = true;
    m_ranked_at = camera;
    m_ranked_frame = m_frame;
    m_cells_in = false;
    ++m_rankings;
    const u32 cells = m_stats.cells_waiting, things = m_stats.things_waiting;
    m_stats = {};
    m_stats.cells_waiting = cells;
    m_stats.things_waiting = things;
    m_ranked.clear();
    m_near.clear();
    const auto offer = [&](const world::WaterObstacle& o) {
        const double d = std::hypot(o.x - camera.x, o.z - camera.z);
        if (d > k_reach + o.radius) return false;
        m_ranked.emplace_back(std::max(d - o.radius, 0.0) / o.radius, o);
        return true;
    };
    for (const Thing& k : m_things) {
        if (k.has && offer(k.obstacle)) ++m_stats.entities;
    }
    for (const auto& [coord, kept] : m_cells) {
        for (const world::WaterObstacle& o : kept.obstacles) {
            if (offer(o)) ++m_stats.scatter;
        }
    }
    // Nearest first (the bigger, the farther it counts); at most physics' many.
    const usize keep = std::min<usize>(m_ranked.size(), k_most_physics);
    std::partial_sort(m_ranked.begin(), m_ranked.begin() + static_cast<std::ptrdiff_t>(keep), m_ranked.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
    m_stats.found = static_cast<u32>(m_ranked.size());
    for (usize i = 0; i < keep; ++i) {
        m_near.push_back(m_ranked[i].second);
        if (m_ranked[i].second.covered > 0.0f) ++m_stats.covered;
    }
    m_stats.given = static_cast<u32>(std::min<usize>(m_near.size(), k_most));
}

} // namespace giant::editor
