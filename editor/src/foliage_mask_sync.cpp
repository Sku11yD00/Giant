#include "foliage_mask_sync.h"

#include "giant/render/renderer.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace giant::editor {

namespace {

constexpr usize k_batch = 8; // tiles a making (a few milliseconds on a worker at most)

world::CellCoord past(world::CellCoord c, i32 dx, i32 dz) { return {c.x + dx, c.z + dz}; }

// The versions of the ground a tile's texels read: its own and the tiles past it (a texel near its
// far edge blends into the next tile's first samples).
std::array<u64, 4> ground_of(const world::Terrain& t, world::CellCoord c) {
    return {t.version(c), t.version(past(c, 1, 0)), t.version(past(c, 0, 1)), t.version(past(c, 1, 1))};
}

bool overlaps(const world::ScatterArea& a, world::CellCoord c, double size) {
    const double x0 = c.x * size, z0 = c.z * size, x1 = x0 + size, z1 = z0 + size;
    return a.to_x >= x0 && a.from_x <= x1 && a.to_z >= z0 && a.from_z <= z1;
}

} // namespace

FoliageMaskSync::~FoliageMaskSync() { m_jobs.wait(m_done); }

void FoliageMaskSync::drop(render::Renderer& renderer) {
    for (const auto& [c, tile] : m_tiles) {
        if (tile.shown != 0) renderer.set_foliage_mask(c.x, c.z, {});
    }
    m_tiles.clear();
}

void FoliageMaskSync::take_made(render::Renderer& renderer) {
    if (m_job == nullptr || !m_done.done()) return;
    const std::shared_ptr<Job> job = std::move(m_job);
    m_job = nullptr;
    for (usize k = 0; k < job->tiles.size(); ++k) {
        const auto it = m_tiles.find(job->tiles[k]);
        if (it == m_tiles.end() || it->second.asked != job->counts[k]) continue; // (gone, or dropped since)
        it->second.asked = 0;
        if (!renderer.set_foliage_mask(job->tiles[k].x, job->tiles[k].z, std::move(job->texels[k]))) continue;
        it->second.shown = job->counts[k]; // (changed again since: made again)
        m_sent.push_back(job->tiles[k]);
    }
}

void FoliageMaskSync::set_mask(std::shared_ptr<world::DenseMask> mask) {
    m_mask = std::move(mask);
    m_wet.clear();
    m_sea = false;
    for (const world::Water& w : m_mask->water()) {
        if (w.kind == world::WaterKind::sea) m_sea = true;
        m_wet.push_back(world::water_area(w));
    }
}

bool FoliageMaskSync::touches_water(world::CellCoord c) const {
    return m_sea || std::any_of(m_wet.begin(), m_wet.end(), [&](const world::ScatterArea& a) { return overlaps(a, c, m_tile_size); });
}

bool FoliageMaskSync::showing_held() const {
    return std::any_of(m_tiles.begin(), m_tiles.end(),
                       [&](const auto& t) { return t.second.shown != 0 && t.second.shown < m_held_from; });
}

void FoliageMaskSync::start(const world::Terrain& terrain, const DVec3& around) {
    // The tiles waiting: those with no mask yet first (a masked kind grows nothing there), then
    // nearest the camera.
    std::vector<std::tuple<bool, double, world::CellCoord>> waiting;
    for (const auto& [c, tile] : m_tiles) {
        if (tile.wanted == tile.shown || tile.asked != 0) continue;
        const double x = (c.x + 0.5) * m_tile_size - around.x, z = (c.z + 0.5) * m_tile_size - around.z;
        waiting.emplace_back(tile.shown != 0, x * x + z * z, c);
    }
    if (waiting.empty()) return;
    const usize n = std::min(waiting.size(), k_batch);
    std::partial_sort(waiting.begin(), waiting.begin() + static_cast<std::ptrdiff_t>(n), waiting.end(),
                      [](const auto& a, const auto& b) {
                          return std::tie(std::get<0>(a), std::get<1>(a)) < std::tie(std::get<0>(b), std::get<1>(b));
                      });
    auto job = std::make_shared<Job>();
    // The ground the texels read where water may reach, copied (the terrain changes on this thread
    // while the worker reads).
    auto ground = std::make_shared<world::Terrain>(m_tile_size, terrain.holes());
    ground->set_samples(m_samples);
    const bool dry = !m_mask->water().empty();
    for (usize k = 0; k < n; ++k) {
        const world::CellCoord c = std::get<2>(waiting[k]);
        Tile& tile = m_tiles[c];
        tile.asked = tile.wanted;
        job->tiles.push_back(c);
        job->counts.push_back(tile.wanted);
        if (!dry || !touches_water(c)) continue;
        for (const world::CellCoord g : {c, past(c, 1, 0), past(c, 0, 1), past(c, 1, 1)}) {
            if (ground->find(g) != nullptr) continue;
            if (const world::Terrain::Heights* h = terrain.find(g)) ground->set(g, *h);
        }
    }
    job->texels.resize(n);
    m_job = job;
    m_jobs.submit(m_done, [job, ground, mask = std::shared_ptr<const world::DenseMask>(m_mask)] {
        for (usize k = 0; k < job->tiles.size(); ++k) job->texels[k] = world::dense_mask_tile(*mask, *ground, job->tiles[k]);
    });
    m_made += n;
}

void FoliageMaskSync::update(const world::Scene& scene, const DVec3& around, double reach, render::Renderer& renderer) {
    m_sent.clear();
    const world::Terrain& terrain = scene.terrain;
    reach = std::min(reach, static_cast<double>(render::k_max_foliage_reach));
    // The drawn masked layers' bits (a layer only kept out of water counts only with water).
    const u32 held = m_bits.held();
    // The recipe's trails and roads, worked out again only when they change.
    // (None looked at while no drawn dense layer keeps off them.)
    const bool kept_off = std::any_of(scene.scatter.begin(), scene.scatter.end(), [](const world::ScatterLayer& l) {
        return l.dense && l.keep_off_paths && l.visible && !l.items.empty();
    });
    if (!kept_off) {
        m_paths.clear();
    } else if (!world::same_surfaced_paths(m_paths, scene.recipe)) {
        (void)world::follow_surfaced_paths(m_paths, scene.recipe);
    }
    m_bits.update(scene.scatter, world::has_water(scene.water), !m_paths.empty());
    if (m_bits.held() != held) m_held_from = m_count + 1; // (tiles marked from now on are made without them)
    const bool any = m_bits.size() > 0;
    if (!any || !(reach > 0.0) || terrain.empty() || !std::isfinite(around.x) || !std::isfinite(around.z)) {
        // (FoliageGroundSync dropped the renderer's tiles too when the reach or terrain went.)
        drop(renderer);
        m_bits.release_held(); // (no tile shows them)
        if (!any && !m_mask->empty()) set_mask(std::make_shared<world::DenseMask>());
        take_made(renderer); // (let a making in flight go: its tiles are gone)
        return;
    }
    if (terrain.identity() != m_identity || terrain.tile_size() != m_tile_size || terrain.samples() != m_samples) {
        m_tiles.clear(); // (FoliageGroundSync's new grid dropped the renderer's)
        m_identity = terrain.identity();
        m_tile_size = terrain.tile_size();
        m_samples = terrain.samples();
        set_mask(m_mask); // (the water's tiles at the new size)
    }
    take_made(renderer);
    // The rules: what changed marks the tiles near it (or all).
    const auto mark = [&](Tile& t) { t.wanted = ++m_count; };
    if (!world::same_dense_mask(*m_mask, scene.scatter, scene.water, m_bits, m_paths)) {
        // A stroke going on: its new dabs' tiles (the mask changed in place when no making reads it).
        m_added.clear();
        std::shared_ptr<world::DenseMask> grown =
            m_mask.use_count() == 1 ? m_mask : std::make_shared<world::DenseMask>(*m_mask); // (the water shared)
        if (world::extend_dense_mask(*grown, scene.scatter, scene.water, m_bits, m_added, m_paths)) {
            for (auto& [c, tile] : m_tiles) {
                for (const world::ScatterArea& a : m_added) {
                    if (overlaps(a, c, m_tile_size)) {
                        mark(tile);
                        break;
                    }
                }
            }
            m_mask = std::move(grown);
        } else {
            auto next = std::make_shared<world::DenseMask>(world::dense_mask(scene.scatter, scene.water, m_bits, m_paths));
            const std::optional<std::vector<world::DenseMaskChange>> changes = world::dense_mask_changes(*m_mask, *next);
            for (auto& [c, tile] : m_tiles) {
                if (!changes) {
                    mark(tile);
                    continue;
                }
                for (const world::DenseMaskChange& ch : *changes) {
                    if (overlaps(ch.area, c, m_tile_size) && !world::dense_mask_keeps_tile(*next, ch, terrain, c)) {
                        mark(tile);
                        break;
                    }
                }
            }
            set_mask(std::move(next));
        }
    }
    const double size = m_tile_size;
    const auto span = [&](double margin, double v, i64& lo, i64& hi) {
        lo = static_cast<i64>(std::floor((v - reach - margin) / size));
        hi = static_cast<i64>(std::floor((v + reach + margin) / size));
    };
    // Kept within two tiles past the reach, as the ground's.
    i64 kx0 = 0, kx1 = 0, kz0 = 0, kz1 = 0;
    span(2.0 * size, around.x, kx0, kx1);
    span(2.0 * size, around.z, kz0, kz1);
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        const world::CellCoord c = it->first;
        if (c.x >= kx0 && c.x <= kx1 && c.z >= kz0 && c.z <= kz1) {
            ++it;
            continue;
        }
        if (it->second.shown != 0) renderer.set_foliage_mask(c.x, c.z, {});
        it = m_tiles.erase(it);
    }
    // Wanted: every tile with ground within the reach and a tile, as FoliageGroundSync's.
    const bool dry = !m_mask->water().empty();
    i64 x0 = 0, x1 = 0, z0 = 0, z1 = 0;
    span(size, around.x, x0, x1);
    span(size, around.z, z0, z1);
    for (i64 z = z0; z <= z1; ++z) {
        for (i64 x = x0; x <= x1; ++x) {
            const world::CellCoord c{static_cast<i32>(x), static_cast<i32>(z)};
            if (terrain.version(c) == 0) continue; // (no ground: nothing grows; kept while near)
            const auto [it, fresh] = m_tiles.try_emplace(c);
            Tile& tile = it->second;
            const std::array<u64, 4> ground = ground_of(terrain, c);
            if (fresh) {
                mark(tile);
            } else if (dry && ground != tile.ground && touches_water(c)) {
                mark(tile); // (its ground moved: what is under water may have)
            }
            tile.ground = ground;
        }
    }
    // The bits let go: free again once no tile shows them.
    if (m_bits.held() != 0 && !showing_held()) m_bits.release_held();
    if (m_job == nullptr) start(terrain, around);
}

void FoliageMaskSync::finish(const world::Scene& scene, const DVec3& around, double reach, render::Renderer& renderer) {
    std::vector<world::CellCoord> sent;
    for (;;) {
        update(scene, around, reach, renderer);
        sent.insert(sent.end(), m_sent.begin(), m_sent.end());
        if (m_job == nullptr) break;
        m_jobs.wait(m_done);
    }
    m_sent = std::move(sent);
}

} // namespace giant::editor
