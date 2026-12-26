#include "scatter_placer.h"

#include "mesh_library.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>

namespace giant::editor {

namespace {

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xBF58476D1CE4E5B9ull;
}

bool in_i32(i64 v) { return v >= std::numeric_limits<i32>::min() && v <= std::numeric_limits<i32>::max(); }

} // namespace

// A dent reaching a cell, ready for its points: its turn and reach worked out once.
struct CellCrusher {
    world::Dent dent;
    double x = 0.0, z = 0.0, c = 1.0, s = 0.0, reach = 0.0;
};

// Drops the points from `from` on that lie where the dents pressed the ground down at least
// `deep` times their scale (an item about a metre across at scale 1). Trees fall instead and a
// kit (a building, a fence) stands: kept.
static void crush_points(std::span<const CellCrusher> dents, const world::ScatterLayer& layer, float deep,
                         std::vector<world::ScatterPoint>& points, usize from) {
    usize out = from;
    for (usize n = from; n < points.size(); ++n) {
        const world::ScatterPoint& p = points[n];
        bool crushed = false;
        const bool soft = p.item >= layer.items.size() ||
                          (!layer.items[p.item].tree && layer.items[p.item].shape != world::Shape::kit);
        if (soft) {
            double lowered = 0.0;
            for (const CellCrusher& d : dents) {
                const double dx = p.transform.position.x - d.x, dz = p.transform.position.z - d.z;
                if (std::abs(dx) > d.reach || std::abs(dz) > d.reach) continue;
                lowered -= static_cast<double>(world::dent_offset(d.dent, dx * d.c + dz * d.s, dz * d.c - dx * d.s));
            }
            crushed = lowered >= static_cast<double>(deep * p.transform.scale.x);
        }
        if (!crushed) points[out++] = p;
    }
    points.resize(out);
}

u64 ScatterPlacer::spot_hash(const world::ScatterPoint& p) {
    return mix(mix(mix(0x5CA77E2ull, std::bit_cast<u64>(p.transform.position.x)), std::bit_cast<u64>(p.transform.position.z)),
               p.layer);
}

u64 ScatterPlacer::thin_to(std::vector<world::ScatterPoint>& points, const std::vector<u32>& weights,
                           const std::vector<u32>& first, u64 most, u64& below) {
    const auto weight = [&](const world::ScatterPoint& p) -> u64 { return weights[first[p.layer] + p.item]; };
    // Only those hashing under `below` stay (what an earlier thinning left out stays out).
    if (below != std::numeric_limits<u64>::max()) {
        std::erase_if(points, [&](const world::ScatterPoint& p) { return spot_hash(p) >= below; });
    }
    u64 total = 0;
    for (const world::ScatterPoint& p : points) total += weight(p);
    if (total <= most) return total;
    // Ranked by the hash of where each stands (and its layer): an even, fixed pick over the whole cell.
    std::vector<std::pair<u64, u32>> order;
    order.reserve(points.size());
    for (usize n = 0; n < points.size(); ++n) order.emplace_back(spot_hash(points[n]), static_cast<u32>(n));
    // Only the lowest `most` + 1 put in order (each point is at least one instance, so no more are
    // kept): far less than sorting them all when a dense layer comes to a full cell.
    usize sorted = static_cast<usize>(std::min<u64>(order.size(), most + 1));
    std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(sorted), order.end());
    u64 kept = 0;
    usize count = 0;
    for (; count < order.size(); ++count) {
        if (count == sorted) { // (items of no instances: the rest in order too)
            std::sort(order.begin() + static_cast<std::ptrdiff_t>(sorted), order.end());
            sorted = order.size();
        }
        const u64 w8 = weight(points[order[count].second]);
        if (kept + w8 > most) break;
        kept += w8;
    }
    // (Points at the same place, of one layer, hash alike: all kept or none, or the next call would
    // drop the one kept here and the cell fall under the cap.)
    while (count > 0 && order[count - 1].first == order[count].first) {
        --count;
        kept -= weight(points[order[count].second]);
    }
    below = order[count].first; // (count < size: the total is over `most`)
    std::vector<u8> keep(points.size(), 0);
    for (usize n = 0; n < count; ++n) keep[order[n].second] = 1;
    usize out = 0;
    for (usize n = 0; n < points.size(); ++n) {
        if (keep[n] != 0) points[out++] = points[n];
    }
    points.resize(out);
    return kept;
}

// Whether a placement draws just what the cell draws now: the same points, each drawing as many things,
// and every layer they name with the same name and items (all that is drawn of a layer, its trees and
// what blocks the way included; another layer may differ, and so may their rules and graphs).
bool ScatterPlacer::same_drawn(const Placed& now, const Result& r) {
    if (now.cell.instances != r.placed.instances || !(now.cell.points == r.placed.points)) return false;
    if (now.cell.layers == nullptr || r.placed.layers == nullptr) return false;
    const Layers& a = *now.cell.layers;
    const Layers& b = *r.placed.layers;
    std::vector<u8> named(std::max(a.size(), b.size()), 0);
    std::vector<usize> first_a(a.size() + 1, 0), first_b(b.size() + 1, 0);
    for (usize k = 0; k < a.size(); ++k) first_a[k + 1] = first_a[k] + a[k].items.size();
    for (usize k = 0; k < b.size(); ++k) first_b[k + 1] = first_b[k] + b[k].items.size();
    for (const world::ScatterPoint& p : r.placed.points) {
        if (p.layer >= a.size() || p.layer >= b.size() || p.item >= a[p.layer].items.size() || p.item >= b[p.layer].items.size()) return false;
        if (now.cell.weights[first_a[p.layer] + p.item] != r.placed.weights[first_b[p.layer] + p.item]) return false;
        if (named[p.layer] != 0) continue;
        named[p.layer] = 1;
        if (now.cell.layers == r.placed.layers) continue;
        if (a[p.layer].name != b[p.layer].name || !(a[p.layer].items == b[p.layer].items)) return false;
    }
    return true;
}

ScatterPlacer::ScatterPlacer() = default;

ScatterPlacer::~ScatterPlacer() {
    m_jobs.wait(m_jobs_done);
    m_more.wait();
}

const ScatterPlacer::Cell* ScatterPlacer::find(world::CellCoord cell) const {
    const auto it = m_cells.find(cell);
    return it == m_cells.end() ? nullptr : &it->second.cell;
}

std::vector<world::CellCoord> ScatterPlacer::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    return out;
}

std::vector<world::CellCoord> ScatterPlacer::cells() const {
    std::vector<world::CellCoord> out;
    out.reserve(m_cells.size());
    for (const auto& [cell, placed] : m_cells) out.push_back(cell);
    return out;
}

void ScatterPlacer::want(world::CellCoord cell, bool first) {
    // An edit's cells (`first`) go to the front, queued already or not, nearest first: all moved at
    // once in the frame's update (one pass over the queue, not one a cell), so a brush stroke's cells
    // are not left waiting behind a whole re-placing of the world.
    if (first) m_front.push_back(cell);
    if (m_queued.insert(cell).second) m_queue.push_back(cell);
}

void ScatterPlacer::bring_forward() {
    if (m_front.empty()) return;
    const std::unordered_set<world::CellCoord, world::CellCoordHash> front(m_front.begin(), m_front.end());
    m_front.clear();
    const auto mid = std::stable_partition(m_queue.begin(), m_queue.end(), [&](world::CellCoord c) { return front.contains(c); });
    std::sort(m_queue.begin(), mid, [&](world::CellCoord a, world::CellCoord b) { return distance2(a) < distance2(b); });
}

// Edits come first (ahead of retries and far cells).
void ScatterPlacer::want_around(world::CellCoord c) {
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const i64 x = i64{c.x} + dx, z = i64{c.z} + dz;
            if (in_i32(x) && in_i32(z)) want({static_cast<i32>(x), static_cast<i32>(z)}, true);
        }
    }
}

// The layers and the ground a cell's placements read (its tile and its
// neighbours'); 0 when the cell has no tile (nothing to place).
u64 ScatterPlacer::key_of(const world::Terrain& terrain, world::CellCoord cell) const {
    if (terrain.find(cell) == nullptr) return 0;
    u64 h = mix(0x51ED270B27u, m_layers_serial);
    // The layers too far to draw here (draw_distance): crossing one places the cell again.
    const double d2 = reach_distance2(cell);
    for (usize k = 0; k < m_layers->size(); ++k) {
        if (out_of_reach((*m_layers)[k], d2)) h = mix(h, 0xD15700 + k);
    }
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const i64 x = i64{cell.x} + dx, z = i64{cell.z} + dz;
            const u64 v = in_i32(x) && in_i32(z) ? terrain.version({static_cast<i32>(x), static_cast<i32>(z)}) : 0;
            h = mix(h, v);
        }
    }
    // Where the world the graphs read changed near the cell (what a cell reads lies within the reach
    // the changes were grown by).
    const double x0 = cell.x * world::k_cell_size, z0 = cell.z * world::k_cell_size;
    h = mix(h, m_world.stamp(x0, z0, x0 + world::k_cell_size, z0 + world::k_cell_size));
    if (const auto c = m_crushed.find(cell); c != m_crushed.end()) h = mix(h, 0xC2D5u + c->second);
    return h == 0 ? 1 : h;
}

bool ScatterPlacer::out_of_reach(const world::ScatterLayer& l, double distance2) {
    const double d = static_cast<double>(l.draw_distance);
    return d > 0.0 && distance2 > d * d;
}

// From the camera's cell's centre (not the camera): a camera bobbing about in its cell, or across a
// border and back, does not flip the cells round a layer's draw distance each time.
double ScatterPlacer::reach_distance2(world::CellCoord cell) const {
    const double dx = (double(cell.x) - double(m_camera_cell.x)) * world::k_cell_size;
    const double dz = (double(cell.z) - double(m_camera_cell.z)) * world::k_cell_size;
    return dx * dx + dz * dz;
}

double ScatterPlacer::distance2(world::CellCoord cell) const {
    const double dx = (cell.x + 0.5) * world::k_cell_size - camera.x;
    const double dz = (cell.z + 0.5) * world::k_cell_size - camera.z;
    return dx * dx + dz * dz;
}

bool ScatterPlacer::in_range(world::CellCoord cell) const { return distance2(cell) <= radius * radius; }

// Every placement goes now (another scene, other ground): nothing stale
// drawn while the new ones are made; results on their way are not wanted.
void ScatterPlacer::drop_all() {
    for (const auto& [cell, placed] : m_cells) m_changed.push_back(cell);
    m_cells.clear();
    m_cut_short.clear();
    m_capped.clear();
    m_wanted.clear();
    m_repaint.clear();
    m_instances = 0;
}

bool ScatterPlacer::only_grime_differs(const Layers& from) const {
    if (from.size() != m_layers->size()) return false;
    for (usize k = 0; k < from.size(); ++k) {
        const world::ScatterLayer &a = from[k], &b = (*m_layers)[k];
        if (a.name != b.name || a.dense != b.dense || !world::same_but_grime(a.items, b.items)) return false;
    }
    return true;
}

void ScatterPlacer::repaint(usize room) {
    usize spent = 0;
    // (Cells hold a few lists of layers between them: each looked at once.)
    std::unordered_map<const Layers*, bool> takes;
    std::vector<u8> named;
    while (!m_repaint.empty() && spent < room) {
        const world::CellCoord coord = m_repaint.front();
        m_repaint.pop_front();
        const auto it = m_cells.find(coord);
        if (it == m_cells.end()) continue;
        Cell& cell = it->second.cell;
        if (cell.layers == m_layers) continue; // (placed since)
        const auto [known, fresh] = takes.try_emplace(cell.layers.get(), false);
        if (fresh) known->second = only_grime_differs(*cell.layers);
        if (!known->second) continue; // (other layers since: it is placed again)
        named.assign(m_layers->size(), 0);
        bool differs = false;
        for (const world::ScatterPoint& p : cell.points) {
            if (named[p.layer] != 0) continue;
            named[p.layer] = 1;
            differs = differs || !world::same_scatter_grime(std::span(*m_layers).subspan(p.layer, 1), std::span(*cell.layers).subspan(p.layer, 1));
        }
        cell.layers = m_layers; // (its serial stays: what stands on its points stands as it did)
        if (!differs) continue;
        spent += cell.instances;
        ++m_repainted;
        m_changed.push_back(coord);
    }
}

double ScatterPlacer::farthest2() const {
    double farthest = -1.0;
    for (const auto& [cell, placed] : m_cells) farthest = std::max(farthest, distance2(cell));
    return farthest;
}

double ScatterPlacer::left_out_from() const {
    double least = std::numeric_limits<double>::infinity();
    for (const world::CellCoord c : m_cut_short) {
        // (Nearer than the nearest so far first: few are, so few are looked up.)
        if (const double d = distance2(c); d < least && !m_cells.contains(c)) least = d;
    }
    return std::sqrt(least);
}

// Takes a cell's placements away (room freed for cells cut short).
void ScatterPlacer::remove(world::CellCoord cell) {
    const auto it = m_cells.find(cell);
    if (it == m_cells.end()) return;
    m_instances -= it->second.cell.instances;
    m_cells.erase(it);
    m_changed.push_back(cell);
    m_freed = true;
}

u32 ScatterPlacer::draws_of(const world::Scene& scene, const world::ScatterItem& item) const {
    const auto file = [&](const std::string& path) -> u32 {
        const MeshLibrary::Mesh* mesh = meshes == nullptr ? nullptr : meshes->find_normalized(path);
        return mesh == nullptr ? 1u : std::max(mesh->scattered_parts, 1u);
    };
    if (item.shape == world::Shape::mesh) return file(item.mesh);
    if (item.shape != world::Shape::kit) return 1;
    const world::Kit* kit = scene.find_kit(item.kit);
    u32 draws = 0;
    if (kit != nullptr) {
        for (const world::KitPiece& p : kit->pieces) draws += p.shape == world::Shape::mesh ? file(p.mesh) : 1u;
    }
    return draws;
}

void ScatterPlacer::update(const world::Scene& scene, const world::TerrainChanges& changes) {
    const world::Terrain& terrain = scene.terrain;
    bool all = changes.all;
    if (terrain.identity() != m_terrain) {
        m_terrain = terrain.identity();
        drop_all();
        all = true;
    }
    // What a point of each item draws, where that is not one thing (kits, files in parts): a
    // change (a kit's pieces, a file in parts loaded) places every cell again, as a layer change does.
    u64 kits = 0x6B17u;
    u64 at = 0;
    for (const world::ScatterLayer& l : scene.scatter) {
        for (const world::ScatterItem& i : l.items) {
            ++at;
            if (l.dense) continue; // (grown by the GPU: nothing is placed)
            const u32 draws = draws_of(scene, i);
            if (draws != 1) kits = mix(mix(kits, at), draws);
        }
    }
    const bool regrimed = !world::same_scatter_grime(scene.scatter, *m_layers);
    const bool replace = !world::same_placed_layers(scene.scatter, scene.scatter_graphs, *m_layers) || kits != m_kits;
    if (regrimed && !replace) {
        m_layers = std::make_shared<const Layers>(world::placed_layers(scene.scatter, scene.scatter_graphs));
    }
    if (replace) {
        // Brush strokes alone: only the cells near them are placed again (their keys take the stamp).
        const auto brushed = kits == m_kits ? world::brushed_areas(scene.scatter, scene.scatter_graphs, *m_layers) : std::nullopt;
        // (Subgraphs expanded, dense layers blanked.)
        m_layers = std::make_shared<const Layers>(world::placed_layers(scene.scatter, scene.scatter_graphs));
        m_kits = kits;
        if (brushed) {
            m_world.mark(*brushed, world::k_max_scatter_brush_reach);
        } else {
            ++m_layers_serial;
            all = true;
        }
    }
    if (regrimed) { // (from the nearest again: a slider dragged shows at once where the camera is)
        std::vector<std::pair<double, world::CellCoord>> cells;
        cells.reserve(m_cells.size());
        for (const auto& [cell, placed] : m_cells) cells.emplace_back(distance2(cell), cell);
        std::sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        m_repaint.clear();
        for (const auto& [d, cell] : cells) m_repaint.push_back(cell);
    }
    repaint(instances_per_frame);
    // The world the graphs look at (made on a worker): where it changed, the cells near are placed again.
    m_world.update(scene, *m_layers);
    std::vector<world::ScatterArea> world_areas;
    if (m_world.serial() != m_world_serial) {
        if (auto areas = m_world.changed_since(m_world_serial)) {
            world_areas = std::move(*areas);
        } else {
            all = true;
        }
        m_world_serial = m_world.serial();
    }
    const world::CellCoord camera_cell = world::cell_of({camera.x, 0.0, camera.z});
    const bool moved = !(camera_cell == m_camera_cell) || radius != m_radius;
    m_camera_cell = camera_cell;
    m_radius = radius;
    // (A larger budget is room freed: the cells it left out try again.)
    m_freed = m_freed || max_instances > m_max_instances;
    m_max_instances = max_instances;
    if (moved) {
        // Cells out of range go now, before nearer ones arrive wanting room.
        std::vector<world::CellCoord> gone;
        for (const auto& [cell, placed] : m_cells) {
            if (!in_range(cell)) gone.push_back(cell);
        }
        for (const world::CellCoord c : gone) remove(c);
        std::erase_if(m_cut_short, [&](world::CellCoord c) { return !in_range(c); });
        std::erase_if(m_capped, [&](world::CellCoord c) { return !in_range(c); });
        std::erase_if(m_wanted, [&](const auto& w) { return !in_range(w.first); }); // their results are not wanted
    }
    if (all || moved) {
        // Cells come in or go out of range (or all change): nearest first.
        for (const auto& [cell, heights] : terrain.tiles()) {
            if (all || in_range(cell)) want(cell);
        }
        for (const auto& [cell, placed] : m_cells) want(cell);
        std::vector<world::CellCoord> queue(m_queue.begin(), m_queue.end());
        std::sort(queue.begin(), queue.end(),
                  [&](world::CellCoord a, world::CellCoord b) { return distance2(a) < distance2(b); });
        m_queue.assign(queue.begin(), queue.end());
    } else {
        for (const world::CellCoord c : changes.tiles) want_around(c);
        // The cells touching where the world changed (their keys take its stamp) and in range: the
        // area clipped to the camera's square, or every tile when that holds more cells than there are.
        for (const world::ScatterArea& a : world_areas) {
            const world::CellCoord lo = world::cell_of({std::max(a.from_x, camera.x - radius), 0.0, std::max(a.from_z, camera.z - radius)});
            const world::CellCoord hi = world::cell_of({std::min(a.to_x, camera.x + radius), 0.0, std::min(a.to_z, camera.z + radius)});
            if (hi.x < lo.x || hi.z < lo.z) continue;
            const world::CellCoord alo = world::cell_of({a.from_x, 0.0, a.from_z}), ahi = world::cell_of({a.to_x, 0.0, a.to_z});
            const double cells = (double(hi.x) - lo.x + 1.0) * (double(hi.z) - lo.z + 1.0);
            if (cells > double(terrain.tiles().size())) {
                for (const auto& [cell, heights] : terrain.tiles()) {
                    if (cell.x >= alo.x && cell.x <= ahi.x && cell.z >= alo.z && cell.z <= ahi.z && in_range(cell)) want(cell);
                }
                continue;
            }
            for (i64 z = lo.z; z <= hi.z; ++z) {
                for (i64 x = lo.x; x <= hi.x; ++x) {
                    const world::CellCoord c{static_cast<i32>(x), static_cast<i32>(z)};
                    if (in_range(c) && terrain.find(c) != nullptr) want(c, true); // (an edit's: first)
                }
            }
        }
    }

    // Finished placements swap in whole, within the instance budget.
    {
        std::vector<Result> done;
        {
            const std::lock_guard lock(m_mutex);
            done.swap(m_done);
        }
        // (No longer in flight once back: the workers may start others while these wait their turn.)
        m_in_flight -= static_cast<u32>(std::min<usize>(done.size(), m_in_flight));
        for (Result& r : done) m_arrived.push_back(std::move(r));
    }
    usize instances = 0;
    bool first = true;
    while (!m_arrived.empty()) {
        Result& r = m_arrived.front();
        const auto w = m_wanted.find(r.cell);
        // Results no longer wanted (a newer placement is on its way, or the cell went) go at once,
        // taking none of the frame's budget.
        if (w == m_wanted.end() || w->second.serial != r.serial) {
            ++m_discarded;
            m_arrived.pop_front();
            continue;
        }
        // (Placed while the grime changed: it arrives with the newest.)
        if (r.placed.layers != m_layers && only_grime_differs(*r.placed.layers)) r.placed.layers = m_layers;
        // The same points from the same layers' items as drawn now (another layer changed, or the
        // world away from what it reads): nothing changes, nothing is drawn again, no budget taken.
        if (const auto now = m_cells.find(r.cell); now != m_cells.end() && same_drawn(now->second, r)) {
            m_wanted.erase(w);
            now->second.key = r.key;
            now->second.cell.layers = r.placed.layers; // (the old list freed with the last cell holding it)
            if (r.capped) {
                m_capped.insert(r.cell);
            } else {
                m_capped.erase(r.cell);
            }
            m_cut_short.erase(r.cell);
            ++m_placed_count;
            ++m_unchanged;
            m_arrived.pop_front();
            continue;
        }
        if (!first && instances + r.placed.instances > instances_per_frame) break;
        first = false;
        {
            m_wanted.erase(w);
            const u64 was = [&] {
                const auto it = m_cells.find(r.cell);
                return it == m_cells.end() ? u64{0} : it->second.cell.instances;
            }();
            u64 others = m_instances - was;
            bool evicted = false;
            if (others + r.placed.instances > max_instances) {
                // Over the whole budget: farther cells make room (they are
                // left out, to come back when there is room), then what
                // still does not fit is cut.
                const double d = distance2(r.cell);
                std::vector<std::pair<double, world::CellCoord>> farther;
                for (const auto& [cell, placed] : m_cells) {
                    const double e = distance2(cell);
                    if (e > d) farther.emplace_back(e, cell);
                }
                std::sort(farther.begin(), farther.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                for (const auto& [e, cell] : farther) {
                    if (others + r.placed.instances <= max_instances) break;
                    const auto it = m_cells.find(cell);
                    others -= it->second.cell.instances;
                    m_instances -= it->second.cell.instances;
                    m_cells.erase(it);
                    m_changed.push_back(cell);
                    m_cut_short.insert(cell);
                    evicted = true;
                }
            }
            if (others + r.placed.instances > max_instances) {
                const u64 room = max_instances > others ? max_instances - others : 0;
                u64 kept = 0;
                usize n = 0;
                for (; n < r.placed.points.size(); ++n) {
                    const world::ScatterPoint& p = r.placed.points[n];
                    const u64 w8 = r.placed.weights[r.first[p.layer] + p.item];
                    if (kept + w8 > room) break;
                    kept += w8;
                }
                r.placed.points.resize(n);
                r.placed.instances = kept;
                r.cut_short = true;
            }
            instances += r.placed.instances;
            ++m_placed_count;
            if (r.cut_short) {
                m_cut_short.insert(r.cell);
            } else {
                m_cut_short.erase(r.cell);
            }
            if (r.capped) {
                m_capped.insert(r.cell);
            } else {
                m_capped.erase(r.cell);
            }
            if (r.placed.points.empty()) {
                remove(r.cell);
            } else {
                m_freed = m_freed || r.placed.instances < was;
                m_instances = m_instances - was + r.placed.instances;
                r.placed.serial = r.serial;
                m_cells[r.cell] = {std::move(r.placed), r.key};
                m_changed.push_back(r.cell);
            }
            // An eviction may free more than this cell took: the rest is room.
            m_freed = m_freed || (evicted && m_instances < max_instances);
        }
        m_arrived.pop_front();
    }
    // Room freed: the cells cut short (or left out) by the budget try again,
    // nearest first: all of them while there is room, else those nearer
    // than the farthest cell placed (they may take its room).
    if (m_freed && !m_cut_short.empty()) {
        const double farthest = m_instances < max_instances ? -1.0 : farthest2();
        std::vector<world::CellCoord> retry;
        for (const world::CellCoord c : m_cut_short) {
            if (m_instances < max_instances || distance2(c) < farthest) retry.push_back(c);
        }
        // (The look below checks again as the budget fills.)
        std::sort(retry.begin(), retry.end(),
                  [&](world::CellCoord a, world::CellCoord b) { return distance2(a) < distance2(b); });
        for (const world::CellCoord c : retry) want(c);
    }
    m_freed = false;

    bring_forward();
    // Look at the cells wanted: start a placement where the key changed.
    std::optional<double> farthest; // of the cells placed, when the budget is full (worked out once)
    bool any = false;
    for (const world::ScatterLayer& l : *m_layers) any = any || (l.visible && !l.dense && !l.items.empty());
    for (u32 looked = 0; looked < looks_per_frame && !m_queue.empty() && m_in_flight + m_arrived.size() < cells_in_flight; ++looked) {
        const world::CellCoord cell = m_queue.front();
        m_queue.pop_front();
        m_queued.erase(cell);
        const u64 key = in_range(cell) ? key_of(terrain, cell) : 0;
        const auto placed = m_cells.find(cell);
        const auto flying = m_wanted.find(cell);
        if (flying != m_wanted.end() && flying->second.key == key) continue; // on its way
        // A cell the budget cut tries again whatever its key, while it can
        // get room (there is some, or it is nearer than the farthest placed).
        const bool cut = m_cut_short.contains(cell) && [&] {
            if (m_instances < max_instances) return true;
            if (!farthest) farthest = farthest2();
            return distance2(cell) < *farthest;
        }();
        if (flying == m_wanted.end() && !cut && (placed == m_cells.end() ? key == 0 : placed->second.key == key)) {
            continue;
        }
        // Left out, and no room it could take now: it waits for room to free.
        if (flying == m_wanted.end() && !cut && placed == m_cells.end() && key != 0 && m_cut_short.contains(cell)) {
            continue;
        }
        if (key == 0 || !any) {
            // Nothing to place: gone now (and whatever is in flight is not wanted).
            if (flying != m_wanted.end()) m_wanted.erase(flying);
            m_cut_short.erase(cell);
            m_capped.erase(cell);
            remove(cell);
            continue;
        }
        // A copy of the ground it reads (the tile and its neighbours').
        world::Terrain ground;
        ground.set_samples(terrain.samples());
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                const i64 x = i64{cell.x} + dx, z = i64{cell.z} + dz;
                if (!in_i32(x) || !in_i32(z)) continue;
                const world::CellCoord n{static_cast<i32>(x), static_cast<i32>(z)};
                if (const world::Terrain::Heights* h = terrain.find(n)) ground.set(n, *h);
            }
        }
        // What a point of each item draws (draws_of). A layer too far to draw
        // here is not placed (none of its points).
        std::vector<u32> first_item(m_layers->size() + 1, 0);
        std::vector<u32> weights;
        std::vector<u8> too_far(m_layers->size(), 0);
        const double d2 = reach_distance2(cell);
        for (usize k = 0; k < m_layers->size(); ++k) {
            too_far[k] = out_of_reach((*m_layers)[k], d2) ? 1 : 0;
            for (const world::ScatterItem& item : (*m_layers)[k].items) {
                weights.push_back(std::max<u32>(draws_of(scene, item), 1)); // a point costs one at least
            }
            first_item[k + 1] = static_cast<u32>(weights.size());
        }
        // The dents reaching the cell (crushing what is under them).
        std::shared_ptr<std::vector<CellCrusher>> crushing;
        if (!m_crushers.empty() && m_crushed.contains(cell)) {
            const double x0 = cell.x * world::k_cell_size, z0 = cell.z * world::k_cell_size;
            for (const Crusher& d : m_crushers) {
                const double reach = world::dent_reach(d.dent);
                if (d.x + reach < x0 || d.x - reach > x0 + world::k_cell_size || d.z + reach < z0 ||
                    d.z - reach > z0 + world::k_cell_size) {
                    continue;
                }
                if (!crushing) crushing = std::make_shared<std::vector<CellCrusher>>();
                crushing->push_back({d.dent, d.x, d.z, std::cos(static_cast<double>(d.dent.yaw)),
                                     std::sin(static_cast<double>(d.dent.yaw)), reach});
            }
        }
        const u64 serial = ++m_serial;
        m_wanted[cell] = {serial, key};
        ++m_in_flight;
        JobSystem* const more = m_more.next(more_workers, m_jobs.worker_count());
        JobSystem& jobs = more != nullptr ? *more : m_jobs;
        jobs.submit(more != nullptr ? m_more.group() : m_jobs_done,
                    [this, cell, serial, key, too_far = std::move(too_far), layers = m_layers, features = m_world.features(), ground = std::move(ground),
                     weights = std::move(weights), first_item = std::move(first_item), crushers = crushing, deep = crush_depth]() mutable {
            Result r;
            r.cell = cell;
            r.serial = serial;
            r.key = key;
            r.placed.layers = layers;
            // A cell over its cap thinned alike over all its layers (not the first layers kept whole, in
            // row order, and the rest left out).
            // (Thinned as each layer comes, under a falling hash, so a cell never holds much more than
            // its cap plus a layer's points.)
            u64 below = std::numeric_limits<u64>::max();
            for (usize k = 0; k < layers->size(); ++k) {
                if (too_far[k] != 0) continue; // (too far to draw here; layers avoiding it work its points out themselves)
                const usize from = r.placed.points.size();
                world::scatter_cell(*layers, static_cast<u32>(k), ground, cell, r.placed.points, features.get());
                if (crushers) crush_points(*crushers, (*layers)[k], deep, r.placed.points, from);
                r.placed.instances = thin_to(r.placed.points, weights, first_item, k_max_instances_per_cell, below);
            }
            r.capped = below != std::numeric_limits<u64>::max();
            r.placed.weights = std::move(weights);
            r.first = std::move(first_item);
            const std::lock_guard lock(m_mutex);
            m_done.push_back(std::move(r));
        });
    }
}

void ScatterPlacer::crush(std::span<const Crusher> dents) {
    for (const Crusher& d : dents) {
        const double reach = world::dent_reach(d.dent);
        if (!(reach > 0.0) || !(d.dent.depth > 0.0f)) continue;
        // (Full, the newest are not kept: an old one dropped would bring back what it crushed.)
        if (m_crushers.size() >= k_max_crushers) {
            m_crush_full = true;
            continue;
        }
        m_crushers.push_back(d);
        // (Its bowl's cells placed again: their key takes this.)
        ++m_crush_serial;
        const world::CellCoord lo = world::cell_of(DVec3{d.x - reach, 0.0, d.z - reach});
        const world::CellCoord hi = world::cell_of(DVec3{d.x + reach, 0.0, d.z + reach});
        for (i32 z = lo.z; z <= hi.z; ++z) {
            for (i32 x = lo.x; x <= hi.x; ++x) {
                m_crushed[{x, z}] = m_crush_serial;
                want({x, z});
            }
        }
    }
}

void ScatterPlacer::clear_crush() {
    if (m_crushers.empty() && m_crushed.empty()) return;
    m_crushers.clear();
    m_crush_full = false;
    // (Their keys go back: placed again, whole.)
    for (const auto& [cell, serial] : m_crushed) want(cell);
    m_crushed.clear();
}

void ScatterPlacer::finish(const world::Scene& scene, const world::TerrainChanges& changes) {
    const u32 looks = looks_per_frame, flights = cells_in_flight;
    const usize budget = instances_per_frame;
    looks_per_frame = cells_in_flight = std::numeric_limits<u32>::max();
    instances_per_frame = std::numeric_limits<usize>::max();
    m_world.finish(scene, world::placed_layers(scene.scatter, scene.scatter_graphs));
    update(scene, changes);
    for (;;) {
        m_jobs.wait(m_jobs_done);
        m_more.wait();
        update(scene, {});
        if (m_queue.empty() && m_in_flight == 0 && m_arrived.empty() && m_repaint.empty()) break;
    }
    looks_per_frame = looks;
    cells_in_flight = flights;
    instances_per_frame = budget;
}

ScatterStats ScatterPlacer::stats() const {
    ScatterStats s;
    s.cells = static_cast<u32>(m_cells.size());
    for (const auto& [cell, placed] : m_cells) s.points += placed.cell.points.size();
    s.instances = m_instances;
    usize flying = 0; // in flight and not queued again too
    for (const auto& [cell, flight] : m_wanted) flying += m_queued.contains(cell) ? 0u : 1u;
    s.building = static_cast<u32>(m_queue.size() + flying);
    s.cut_short = static_cast<u32>(m_cut_short.size());
    for (const world::CellCoord c : m_capped) s.cut_short += m_cut_short.contains(c) ? 0u : 1u;
    s.placed = m_placed_count;
    s.unchanged = m_unchanged;
    s.repainted = m_repainted;
    s.discarded = m_discarded;
    return s;
}

} // namespace giant::editor
