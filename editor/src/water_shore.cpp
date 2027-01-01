#include "water_shore.h"

#include "giant/world/water.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace giant::editor {

namespace {
double snapped(double v) {
    const double half = 0.5 * WaterShore::k_cells * WaterShore::k_cell;
    return std::floor((v - half) / WaterShore::k_snap + 0.5) * WaterShore::k_snap;
}
// A level with its ring in its two lowest bits (a few millionths of it).
float with_ring(float level, u32 ring) { return std::bit_cast<float>((std::bit_cast<u32>(level) & ~u32{3}) | (ring & 3u)); }
} // namespace

float WaterShore::level_of(float cell) { return cell == k_none ? k_none : std::bit_cast<float>(std::bit_cast<u32>(cell) & ~u32{3}); }
u32 WaterShore::ring_of(float cell) { return cell == k_none ? static_cast<u32>(k_reach) + 1 : std::bit_cast<u32>(cell) & 3u; }

void WaterShore::clear() {
    m_levels.clear();
    m_have = false;
    m_any = false;
    m_building = false;
    m_body_level.clear();
    ++m_version;
}

void WaterShore::start(std::span<const world::Water> water, const Key& key, double base) {
    const usize count = static_cast<usize>(k_cells) * k_cells;
    m_next.assign(count, k_none);
    // (The body's cells: each left at none when its body was folded in.)
    if (m_body_level.size() != count) {
        m_body_level.assign(count, k_none);
        m_body_near.assign(count, 0.0f);
    }
    m_bodies.clear();
    m_parts.clear();
    m_next_key = key;
    m_next_base = base;
    m_part = 0;
    m_row = 0;
    m_ring = 0;
    m_body_x0 = m_body_z0 = 0;
    m_body_x1 = m_body_z1 = -1;
    m_building = true;
    m_sea = k_none;
    const i32 last = static_cast<i32>(k_cells) - 1;
    const auto cells = [&](double lo, double hi, double origin, i32& c0, i32& c1) {
        // (The cells whose middles lie in lo..hi.)
        const double a = std::ceil((lo - origin) / k_cell - 0.5), b = std::floor((hi - origin) / k_cell - 0.5);
        if (!(a <= b) || b < 0.0 || a > static_cast<double>(last)) return false;
        c0 = static_cast<i32>(std::max(a, 0.0));
        c1 = static_cast<i32>(std::min(b, static_cast<double>(last)));
        return true;
    };
    for (const world::Water& w : water) {
        if (!w.visible) continue;
        const usize first = m_parts.size();
        Part part;
        part.body = static_cast<u32>(m_bodies.size());
        if (w.kind == world::WaterKind::river) {
            for (usize s = 0; s + 1 < w.path.size(); ++s) {
                const auto& a = w.path[s];
                const auto& b = w.path[s + 1];
                const double wide = std::max(static_cast<double>(a.width), static_cast<double>(b.width));
                // (A narrow one: half a cell more round it, so a cell whose middle it misses is still looked at.)
                part.narrow = wide < 2.0 * k_cell;
                const double reach = 0.5 * wide + (part.narrow ? 0.5 * k_cell : 0.0);
                if (!std::isfinite(a.x + a.z + b.x + b.z + reach)) continue;
                part.segment = s;
                if (cells(std::min(a.x, b.x) - reach, std::max(a.x, b.x) + reach, key.x, part.x0, part.x1) &&
                    cells(std::min(a.z, b.z) - reach, std::max(a.z, b.z) + reach, key.z, part.z0, part.z1)) {
                    m_parts.push_back(part);
                }
            }
        } else {
            double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
            if (world::water_bounds(w, x0, z0, x1, z1)) {
                if (!std::isfinite(x0 + z0 + x1 + z1)) continue;
                if (!cells(x0, x1, key.x, part.x0, part.x1) || !cells(z0, z1, key.z, part.z0, part.z1)) continue;
            } else {
                // The sea: everywhere no other water is or reaches, laid last (rings' end). Laid as a body it
                // gave every cell a level, the banks of a lake over it too: no ring took the lake's level to
                // them, and no bank far over the sea was ever wet.
                if (std::isfinite(w.level)) {
                    const double level = static_cast<double>(w.level) + static_cast<double>(key.sea) * k_sea_step;
                    m_sea = std::max(m_sea, static_cast<float>(level - base));
                }
                continue;
            }
            m_parts.push_back(part);
        }
        // (A copy of the body as it is now: the build goes on by it whatever the scene's does meanwhile.)
        if (m_parts.size() > first) m_bodies.push_back(w);
    }
    if (!m_parts.empty()) m_row = m_parts.front().z0;
}

void WaterShore::fold() {
    for (i32 z = m_body_z0; z <= m_body_z1; ++z) {
        const usize row = static_cast<usize>(z) * k_cells;
        for (i32 x = m_body_x0; x <= m_body_x1; ++x) {
            float& level = m_body_level[row + static_cast<usize>(x)];
            float& kept = m_next[row + static_cast<usize>(x)];
            kept = std::max(kept, level);
            level = k_none;
        }
    }
    m_body_x0 = m_body_z0 = 0;
    m_body_x1 = m_body_z1 = -1;
}

bool WaterShore::work(u64 budget) {
    u64 done = 0;
    while (m_part < m_parts.size()) {
        const Part& part = m_parts[m_part];
        const world::Water& w = m_bodies[part.body];
        const bool sea = w.kind == world::WaterKind::sea;
        const bool lake = w.kind == world::WaterKind::lake;
        const u64 wide = static_cast<u64>(part.x1 - part.x0 + 1);
        for (; m_row <= part.z1; ++m_row) {
            if (done > 0 && done >= budget) return false;
            const i32 z = m_row;
            const double wz = m_next_key.z + (z + 0.5) * k_cell;
            const usize row = static_cast<usize>(z) * k_cells;
            if (sea || lake) {
                // (One level over it all. A lake's row: its shore's crossings once, the cells from the
                // highest x down, in the lake while the crossings past them are odd.)
                const double level = static_cast<double>(w.level) + (sea ? static_cast<double>(m_next_key.sea) * k_sea_step : 0.0);
                const float rel = static_cast<float>(level - m_next_base);
                if (std::isfinite(w.level)) {
                    if (lake) world::lake_row(w, wz, m_crossings);
                    usize past = 0; // crossings at an x over the cell's
                    for (i32 x = part.x1; x >= part.x0; --x) {
                        if (lake) {
                            const double wx = m_next_key.x + (x + 0.5) * k_cell;
                            while (past < m_crossings.size() && wx < m_crossings[m_crossings.size() - 1 - past]) ++past;
                            if ((past & 1u) == 0) continue;
                        }
                        m_body_level[row + static_cast<usize>(x)] = rel;
                    }
                }
                done += wide / 4 + (lake ? w.outline.size() : 0) + 8;
            } else {
                for (i32 x = part.x0; x <= part.x1; ++x) {
                    const double wx = m_next_key.x + (x + 0.5) * k_cell;
                    double nearness = 0.0;
                    auto here = world::water_part_at(w, part.segment, wx, wz, nearness);
                    if (!here && part.narrow) {
                        // (A stream thinner than the cells: under any of four places round the cell's middle.)
                        for (const auto& [ox, oz] : {std::pair{-0.35, -0.35}, std::pair{0.35, -0.35}, std::pair{-0.35, 0.35}, std::pair{0.35, 0.35}}) {
                            here = world::water_part_at(w, part.segment, wx + ox * k_cell, wz + oz * k_cell, nearness);
                            if (here) break;
                        }
                    }
                    if (!here || !std::isfinite(here->level)) continue;
                    // (Another stretch of the same river had it: the nearer its middle.)
                    float& level = m_body_level[row + static_cast<usize>(x)];
                    float& near = m_body_near[row + static_cast<usize>(x)];
                    if (level != k_none && !(static_cast<float>(nearness) < near)) continue;
                    near = static_cast<float>(nearness);
                    level = static_cast<float>(static_cast<double>(here->level) - m_next_base);
                }
                done += wide * (part.narrow ? 10 : 2) + 8;
            }
        }
        if (m_body_x1 < m_body_x0) {
            m_body_x0 = part.x0, m_body_x1 = part.x1, m_body_z0 = part.z0, m_body_z1 = part.z1;
        } else {
            m_body_x0 = std::min(m_body_x0, part.x0), m_body_x1 = std::max(m_body_x1, part.x1);
            m_body_z0 = std::min(m_body_z0, part.z0), m_body_z1 = std::max(m_body_z1, part.z1);
        }
        ++m_part;
        if (m_part == m_parts.size() || m_parts[m_part].body != part.body) {
            // (The body done: the higher of it and the waters before it kept.)
            done += static_cast<u64>(m_body_x1 - m_body_x0 + 1) * static_cast<u64>(m_body_z1 - m_body_z0 + 1) / 4;
            fold();
        }
        if (m_part < m_parts.size()) m_row = m_parts[m_part].z0;
    }
    return true;
}

bool WaterShore::rings(i32 rows) {
    // Ring by ring out from the water: each cell with none takes the level of the cells next to it (all eight)
    // found the ring before, their mean (on a sloping river the cells up and down it even out to its level
    // beside the bank), and its ring's number. So a bank has the level of the water
    // nearest it (the highest within reach gave a sloping river's banks the level metres upstream, and a
    // pool's the lip's above its fall).
    const i32 n = static_cast<i32>(k_cells);
    if (m_ring == 0) {
        m_ring_levels = m_next;
        m_ring_any = false;
        for (float& v : m_next) {
            if (v != k_none) {
                v = with_ring(v, 0);
                m_ring_any = true;
            }
        }
        m_ring = 1;
        m_ring_row = 0;
        m_ring_found.clear();
        if (m_ring_any) return false;
    } else if (m_ring_any) {
        // (A share of the rows a call; the ring's cells set only once it is whole, so each reads the ring
        // before it alone.)
        const u32 r = m_ring;
        const std::vector<float>& before = m_ring_levels;
        const i32 end = std::min(n, m_ring_row + (rows > 0 ? rows : n));
        for (i32 z = m_ring_row; z < end; ++z) {
            for (i32 x = 0; x < n; ++x) {
                const usize c = static_cast<usize>(z) * k_cells + static_cast<usize>(x);
                if (before[c] != k_none) continue;
                double sum = 0.0;
                u32 count = 0;
                for (i32 qz = std::max(z - 1, 0); qz <= std::min(z + 1, n - 1); ++qz) {
                    for (i32 qx = std::max(x - 1, 0); qx <= std::min(x + 1, n - 1); ++qx) {
                        const float v = before[static_cast<usize>(qz) * k_cells + static_cast<usize>(qx)];
                        if (v == k_none) continue;
                        sum += static_cast<double>(v);
                        ++count;
                    }
                }
                if (count > 0) m_ring_found.push_back({static_cast<u32>(c), static_cast<float>(sum / count)});
            }
        }
        m_ring_row = end;
        if (m_ring_row < n) return false;
        for (const auto& [c, mean] : m_ring_found) {
            m_ring_levels[c] = mean;
            m_next[c] = with_ring(mean, r);
        }
        m_ring_found.clear();
        m_ring_row = 0;
        if (++m_ring <= static_cast<u32>(k_reach)) return false;
    }
    if (m_sea != k_none) {
        // (The sea under all that is left, and over any water lower than it.)
        const float sea = with_ring(m_sea, 0);
        for (float& v : m_next) {
            if (v == k_none || level_of(v) < m_sea) v = sea;
        }
        m_ring_any = true;
    }
    m_levels.swap(m_next);
    m_origin_x = m_next_key.x;
    m_origin_z = m_next_key.z;
    m_base = m_next_base;
    m_built = m_next_key;
    m_have = true;
    m_any = m_ring_any;
    m_building = false;
    m_bodies.clear();
    m_parts.clear();
    ++m_version;
    return true;
}

void WaterShore::step(u64 budget) {
    // (The bodies, then the rings, a share of a ring's rows a call.)
    if (m_ring == 0 && !work(budget)) return;
    rings(budget == ~u64{0} ? 0 : k_ring_rows);
}

void WaterShore::update(std::span<const world::Water> water, u64 version, const DVec3& camera, double sea_swell, bool swash,
                        i64 tide) {
    if (!std::isfinite(camera.x + camera.y + camera.z)) return;
    if (m_building) {
        // (Built to its end whatever has changed since: see the header.)
        step(k_work_a_frame);
        return;
    }
    const double swell = std::isfinite(sea_swell) ? std::clamp(sea_swell, 0.0, 100.0) : 0.0;
    const Key key{version, snapped(camera.x), snapped(camera.z), static_cast<i64>(std::lround(swell / k_sea_step)), swash, tide};
    if (m_have && m_built == key) return;
    // (Heights from a round number near the camera: a float holds a level by a river's millimetres there.)
    start(water, key, std::floor(camera.y / 64.0) * 64.0);
}

void WaterShore::build_now(std::span<const world::Water> water, u64 version, const DVec3& camera, double sea_swell, bool swash) {
    if (!std::isfinite(camera.x + camera.y + camera.z)) return;
    const double swell = std::isfinite(sea_swell) ? std::clamp(sea_swell, 0.0, 100.0) : 0.0;
    start(water, Key{version, snapped(camera.x), snapped(camera.z), static_cast<i64>(std::lround(swell / k_sea_step)), swash, 0},
          std::floor(camera.y / 64.0) * 64.0);
    while (m_building) step(~u64{0});
}

double WaterShore::level_near(double x, double z) const {
    if (m_levels.empty()) return static_cast<double>(k_none);
    const double cx = std::floor((x - m_origin_x) / k_cell), cz = std::floor((z - m_origin_z) / k_cell);
    if (!(cx >= 0.0 && cz >= 0.0 && cx < k_cells && cz < k_cells)) return static_cast<double>(k_none);
    const float level = m_levels[static_cast<usize>(cz) * k_cells + static_cast<usize>(cx)];
    return level == k_none ? static_cast<double>(k_none) : static_cast<double>(level_of(level)) + m_base;
}

u32 WaterShore::ring_near(double x, double z) const {
    if (m_levels.empty()) return static_cast<u32>(k_reach) + 1;
    const double cx = std::floor((x - m_origin_x) / k_cell), cz = std::floor((z - m_origin_z) / k_cell);
    if (!(cx >= 0.0 && cz >= 0.0 && cx < k_cells && cz < k_cells)) return static_cast<u32>(k_reach) + 1;
    return ring_of(m_levels[static_cast<usize>(cz) * k_cells + static_cast<usize>(cx)]);
}

} // namespace giant::editor
