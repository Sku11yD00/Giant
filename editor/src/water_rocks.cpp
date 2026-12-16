#include "water_rocks.h"

#include <chrono>
#include <cmath>

namespace giant::editor {

namespace {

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

} // namespace

std::optional<world::WaterObstacle> WaterRocks::obstacle_of(std::span<const world::Water> water, const Vec3& box_min,
                                                            const Vec3& box_max, const world::Transform& t,
                                                            bool round) {
    // Its box in the world (its corners turned and sized).
    double x0 = 0.0, y0 = 0.0, z0 = 0.0, x1 = 0.0, y1 = 0.0, z1 = 0.0;
    for (int c = 0; c < 8; ++c) {
        const Vec3 corner{(c & 1) ? box_max.x : box_min.x, (c & 2) ? box_max.y : box_min.y,
                          (c & 4) ? box_max.z : box_min.z};
        const Vec3 sized{corner.x * t.scale.x, corner.y * t.scale.y, corner.z * t.scale.z};
        const Vec3 turned = rotate(t.rotation, sized);
        const double x = t.position.x + turned.x, y = t.position.y + turned.y, z = t.position.z + turned.z;
        x0 = c == 0 ? x : std::min(x0, x);
        x1 = c == 0 ? x : std::max(x1, x);
        y0 = c == 0 ? y : std::min(y0, y);
        y1 = c == 0 ? y : std::max(y1, y);
        z0 = c == 0 ? z : std::min(z0, z);
        z1 = c == 0 ? z : std::max(z1, z);
    }
    if (!std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(y0) || !std::isfinite(y1) || !std::isfinite(z0) ||
        !std::isfinite(z1)) {
        return std::nullopt;
    }
    const double cx = 0.5 * (x0 + x1), cz = 0.5 * (z0 + z1);
    const std::optional<world::WaterHere> here = world::water_at(water, cx, cz);
    if (!here) return std::nullopt;
    const double level = here->level;
    if (!(y0 < level)) return std::nullopt; // over the water (on a bank, or above it)
    // Its width at its middle: the circle as big (a box's: of the same area).
    const double hx = 0.5 * (x1 - x0), hz = 0.5 * (z1 - z0), hy = 0.5 * (y1 - y0);
    const double widest = std::sqrt(hx * hz) * (round ? 1.0 : 1.1284);
    world::WaterObstacle o;
    o.x = cx;
    o.z = cz;
    o.level = here->level;
    o.flow_x = here->flow_x;
    o.flow_z = here->flow_z;
    if (y1 < level) {
        // Covered: felt while its top is near enough the surface.
        o.covered = static_cast<float>(level - y1);
        o.radius = static_cast<float>(widest);
        if (!(o.covered <= world::k_obstacle_covered * widest)) return std::nullopt;
    } else if (round && hy > 0.0) {
        // An ellipsoid's width where the surface cuts it.
        const double t_up = (level - 0.5 * (y0 + y1)) / hy;
        o.radius = static_cast<float>(widest * std::sqrt(std::max(1.0 - t_up * t_up, 0.0)));
    } else {
        o.radius = static_cast<float>(widest);
    }
    if (!(o.radius >= k_least_radius) || !(o.radius <= k_most_radius)) return std::nullopt;
    return o;
}

bool WaterRocks::near_water(double x0, double z0, double x1, double z1) const {
    for (const Body& b : m_bodies) {
        if (b.everywhere || (x1 >= b.x0 && x0 <= b.x1 && z1 >= b.z0 && z0 <= b.z1)) return true;
    }
    return false;
}

std::optional<world::WaterObstacle> WaterRocks::of(const world::Scene& scene, const Vec3& lo, const Vec3& hi,
                                                   const world::Transform& t, bool round) const {
    // (Its box round its place, quickly: no body's ground near it, no water.)
    const float reach = std::max({std::fabs(lo.x), std::fabs(lo.y), std::fabs(lo.z), std::fabs(hi.x),
                                  std::fabs(hi.y), std::fabs(hi.z)}) *
                        std::max({std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)}) * 1.7321f;
    if (!std::isfinite(reach)) return std::nullopt;
    if (!near_water(t.position.x - reach, t.position.z - reach, t.position.x + reach, t.position.z + reach)) {
        return std::nullopt;
    }
    return obstacle_of(scene.water, lo, hi, t, round);
}

void WaterRocks::update(const world::Scene& scene, u64 water_version, const MeshLibrary* meshes,
                        const ScatterPlacer* placer, const DVec3& camera) {
    const auto started = std::chrono::steady_clock::now();
    ++m_frame;
    const auto took = [&] {
        m_stats.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
    };
    if (!m_settings.on) {
        m_entities.clear();
        m_cells.clear();
        m_water_version = ~u64{0};
        m_ranked_once = false;
        m_stats = {};
        m_near.clear();
        took();
        return;
    }
    bool changed = !m_ranked_once;
    if (water_version != m_water_version) {
        changed = true;
        // The water changed: every obstacle found again.
        m_water_version = water_version;
        m_entities.clear();
        m_cells.clear();
        m_bodies.clear();
        for (const world::Water& w : scene.water) {
            if (!w.visible) continue;
            Body b;
            b.everywhere = !world::water_bounds(w, b.x0, b.z0, b.x1, b.z1);
            m_bodies.push_back(b);
        }
    }
    if (m_bodies.empty()) {
        m_stats = {};
        m_near.clear();
        took();
        return;
    }
    // The scene's fixed things, each looked at again only when it moved or changed (kept by its
    // place in the list: nothing allocated or looked up for one that stayed put).
    const std::vector<world::Entity>& entities = scene.entities();
    if (scene.identity() != m_list_identity || scene.list_edits() != m_list_edits || m_entities.size() != entities.size()) {
        m_list_identity = scene.identity();
        m_list_edits = scene.list_edits();
        m_entities.assign(entities.size(), Kept{});
        changed = true;
    }
    for (usize i = 0; i < entities.size(); ++i) {
        const world::Entity& e = entities[i];
        Kept& k = m_entities[i];
        // (Hidden, moving or not a solid shape now: none. Far off: not looked at, forgotten.)
        if (!e.visible || e.body != world::BodyKind::fixed || e.person != 0 ||
            (e.shape != world::Shape::mesh && e.shape != world::Shape::cube && e.shape != world::Shape::sphere) ||
            std::fabs(e.transform.position.x - camera.x) > k_reach + 2.0 * k_most_radius ||
            std::fabs(e.transform.position.z - camera.z) > k_reach + 2.0 * k_most_radius) {
            if (k.looked != 0) {
                changed = changed || k.has;
                k = Kept{};
            }
            continue;
        }
        const bool is_mesh = e.shape == world::Shape::mesh;
        // (A mesh not loaded yet: looked for again now and then.)
        const bool waiting = is_mesh && k.mesh == nullptr && meshes != nullptr && (m_frame - k.looked) >= 30;
        if (k.looked == 0 || k.id != e.id || !(k.transform == e.transform) || k.shape != e.shape ||
            (is_mesh && k.mesh_name != e.mesh) || waiting) {
            k.id = e.id;
            k.transform = e.transform;
            k.shape = e.shape;
            k.mesh_name = is_mesh ? e.mesh : std::string();
            k.mesh = is_mesh && meshes != nullptr ? meshes->find_normalized(MeshLibrary::normalize(e.mesh)) : nullptr;
            k.looked = m_frame;
            const bool had = k.has;
            k.has = false;
            Vec3 lo, hi;
            bool round = false;
            if (box_of(e.shape, k.mesh, lo, hi, round)) {
                if (std::optional<world::WaterObstacle> o = of(scene, lo, hi, e.transform, round)) {
                    k.obstacle = *o;
                    k.has = true;
                }
            }
            changed = changed || had || k.has;
        }
    }
    // The scatter's items placed near the camera, each cell's kept until it is placed again.
    if (placer != nullptr) {
        const world::CellCoord lo = world::cell_of({camera.x - k_reach, 0.0, camera.z - k_reach});
        const world::CellCoord hi = world::cell_of({camera.x + k_reach, 0.0, camera.z + k_reach});
        for (i32 cz = lo.z; cz <= hi.z; ++cz) {
            for (i32 cx = lo.x; cx <= hi.x; ++cx) {
                const world::CellCoord coord{cx, cz};
                const ScatterPlacer::Cell* cell = placer->find(coord);
                if (cell == nullptr) continue;
                // (No body's ground over the cell: nothing in it.)
                const double x0 = cx * world::k_cell_size, z0 = cz * world::k_cell_size;
                if (!near_water(x0 - k_most_radius, z0 - k_most_radius, x0 + world::k_cell_size + k_most_radius,
                                z0 + world::k_cell_size + k_most_radius)) {
                    continue;
                }
                CellKept& kept = m_cells[coord];
                if (kept.seen == 0 || kept.serial != cell->serial) {
                    changed = true;
                    kept.serial = cell->serial;
                    kept.obstacles.clear();
                    const std::vector<world::ScatterLayer>* layers = cell->layers.get();
                    // Each item's box, found once for the cell (none: not a rock).
                    std::vector<std::vector<std::optional<std::pair<Vec3, Vec3>>>> boxes;
                    std::vector<std::vector<u8>> rounds;
                    if (layers != nullptr) {
                        boxes.resize(layers->size());
                        rounds.resize(layers->size());
                        for (usize l = 0; l < layers->size(); ++l) {
                            const world::ScatterLayer& layer = (*layers)[l];
                            boxes[l].resize(layer.items.size());
                            rounds[l].resize(layer.items.size(), 0);
                            for (usize i = 0; i < layer.items.size(); ++i) {
                                const world::ScatterItem& item = layer.items[i];
                                if (item.tree) continue; // (its box is its crown)
                                const MeshLibrary::Mesh* mesh =
                                    item.shape == world::Shape::mesh && meshes != nullptr
                                        ? meshes->find_normalized(MeshLibrary::normalize(item.mesh))
                                        : nullptr;
                                Vec3 blo, bhi;
                                bool round = false;
                                if (!box_of(item.shape, mesh, blo, bhi, round)) continue;
                                // (Too small to part the water even at its biggest: grass, pebbles.)
                                const float most = std::max(bhi.x - blo.x, bhi.z - blo.z) * 0.5f *
                                                   std::max(item.scale_max, item.scale_min);
                                if (!(most >= k_least_radius)) continue;
                                boxes[l][i] = std::pair{blo, bhi};
                                rounds[l][i] = round ? 1 : 0;
                            }
                        }
                    }
                    for (const world::ScatterPoint& p : cell->points) {
                        if (p.layer >= boxes.size() || p.item >= boxes[p.layer].size()) continue;
                        const std::optional<std::pair<Vec3, Vec3>>& box = boxes[p.layer][p.item];
                        if (!box) continue;
                        if (std::optional<world::WaterObstacle> o =
                                of(scene, box->first, box->second, p.transform, rounds[p.layer][p.item] != 0)) {
                            kept.obstacles.push_back(*o);
                        }
                    }
                }
                kept.seen = m_frame;
            }
        }
        changed = std::erase_if(m_cells, [&](const auto& kv) { return kv.second.seen != m_frame; }) > 0 || changed;
    } else if (!m_cells.empty()) {
        m_cells.clear();
        changed = true;
    }
    // Ranked again when anything changed or the camera has come a few metres (the nearest few
    // hardly change their order over that: nothing done for what stayed put).
    if (changed || std::hypot(camera.x - m_ranked_at.x, camera.z - m_ranked_at.z) > k_rank_move) {
        rank(camera);
    }
    took();
}

void WaterRocks::rank(const DVec3& camera) {
    m_ranked_once = true;
    m_ranked_at = camera;
    const float ms = m_stats.ms;
    m_stats = {};
    m_stats.ms = ms;
    m_ranked.clear();
    m_near.clear();
    const auto offer = [&](const world::WaterObstacle& o) {
        const double d = std::hypot(o.x - camera.x, o.z - camera.z);
        if (d > k_reach + o.radius) return false;
        m_ranked.emplace_back(std::max(d - o.radius, 0.0) / o.radius, o);
        return true;
    };
    for (const Kept& k : m_entities) {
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
