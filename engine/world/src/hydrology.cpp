#include "giant/world/hydrology.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

namespace giant::world {

namespace {

constexpr float k_nan = std::numeric_limits<float>::quiet_NaN();

// The eight neighbours: x and z steps, sides first then corners.
constexpr i32 k_dx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
constexpr i32 k_dz[8] = {0, 0, 1, -1, 1, 1, -1, -1};

bool ground(const HydroGrid& grid, usize s) {
    return !std::isnan(grid.heights[s]);
}

// The neighbour `k` of sample `s`, or none off the grid.
std::optional<usize> neighbour(const HydroGrid& grid, usize s, u32 k) {
    const i64 i = static_cast<i64>(s % grid.width) + k_dx[k];
    const i64 j = static_cast<i64>(s / grid.width) + k_dz[k];
    if (i < 0 || j < 0 || i >= static_cast<i64>(grid.width) || j >= static_cast<i64>(grid.height)) {
        return std::nullopt;
    }
    return grid.index(static_cast<u32>(i), static_cast<u32>(j));
}

double step_length(const HydroGrid& grid, u32 k) {
    return k < 4 ? grid.spacing : grid.spacing * std::sqrt(2.0);
}

// Whether water at `s` leaves the grid there: on its edge or beside a
// sample with no ground.
bool outlet(const HydroGrid& grid, usize s) {
    for (u32 k = 0; k < 8; ++k) {
        const auto n = neighbour(grid, s, k);
        if (!n || !ground(grid, *n)) {
            return true;
        }
    }
    return false;
}

// Lowest first, then by sample number: the same order every time.
using Entry = std::pair<float, u32>;
using LowestFirst = std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>>;

} // namespace

std::optional<usize> HydroGrid::sample_at(double x, double z) const {
    if (width == 0 || height == 0 || !(spacing > 0.0)) {
        return std::nullopt;
    }
    const double fi = std::round((x - origin_x) / spacing);
    const double fj = std::round((z - origin_z) / spacing);
    if (!(fi >= 0.0) || !(fj >= 0.0) || fi >= static_cast<double>(width) ||
        fj >= static_cast<double>(height)) {
        return std::nullopt;
    }
    return index(static_cast<u32>(fi), static_cast<u32>(fj));
}

HydroGrid hydro_grid(const Terrain& terrain, CellCoord from, CellCoord to) {
    GIANT_ASSERT(from.x <= to.x && from.z <= to.z, "hydro_grid: from must not pass to");
    HydroGrid grid;
    const u32 n = terrain.samples();
    const u32 tiles_x = static_cast<u32>(static_cast<i64>(to.x) - from.x + 1);
    const u32 tiles_z = static_cast<u32>(static_cast<i64>(to.z) - from.z + 1);
    grid.width = tiles_x * n;
    grid.height = tiles_z * n;
    grid.spacing = terrain.spacing();
    grid.origin_x = from.x * terrain.tile_size();
    grid.origin_z = from.z * terrain.tile_size();
    grid.heights.assign(grid.size(), k_nan);
    for (u32 tz = 0; tz < tiles_z; ++tz) {
        for (u32 tx = 0; tx < tiles_x; ++tx) {
            const CellCoord cell{from.x + static_cast<i32>(tx), from.z + static_cast<i32>(tz)};
            const Terrain::Heights* tile = terrain.find(cell);
            if (!tile) {
                continue;
            }
            for (u32 j = 0; j < n; ++j) {
                std::copy_n(tile->begin() + static_cast<std::ptrdiff_t>(j) * n, n,
                            grid.heights.begin() +
                                static_cast<std::ptrdiff_t>(grid.index(tx * n, tz * n + j)));
            }
        }
    }
    return grid;
}

Drainage drain(const HydroGrid& grid) {
    GIANT_ASSERT(grid.heights.size() == grid.size(), "a grid's heights are width x height");
    Drainage d;
    d.filled = grid.heights;
    d.flows_to.assign(grid.size(), k_drains_off);
    d.order.reserve(grid.size());
    std::vector<u8> closed(grid.size(), 0);
    LowestFirst open;
    for (usize s = 0; s < grid.size(); ++s) {
        if (ground(grid, s) && outlet(grid, s)) {
            closed[s] = 1;
            open.push({d.filled[s], static_cast<u32>(s)});
        }
    }
    // Priority-Flood+epsilon: each sample is reached from a lower one and
    // raised a hair over it where it is not higher, so every sample but the
    // outlets has a strictly lower neighbour and the pops come lowest first.
    while (!open.empty()) {
        const u32 c = open.top().second;
        open.pop();
        d.order.push_back(c);
        for (u32 k = 0; k < 8; ++k) {
            const auto n = neighbour(grid, c, k);
            if (!n || closed[*n] || !ground(grid, *n)) {
                continue;
            }
            closed[*n] = 1;
            if (d.filled[*n] <= d.filled[c]) {
                d.filled[*n] = std::nextafter(d.filled[c], std::numeric_limits<float>::infinity());
            }
            open.push({d.filled[*n], static_cast<u32>(*n)});
        }
    }
    std::reverse(d.order.begin(), d.order.end());
    // Each sample (but an outlet) flows to its steepest lower neighbour.
    for (const u32 s : d.order) {
        if (outlet(grid, s)) {
            continue;
        }
        double steepest = 0.0;
        for (u32 k = 0; k < 8; ++k) {
            const auto n = neighbour(grid, s, k);
            if (!n || !ground(grid, *n)) {
                continue;
            }
            const double fall =
                (static_cast<double>(d.filled[s]) - d.filled[*n]) / step_length(grid, k);
            if (fall > steepest) {
                steepest = fall;
                d.flows_to[s] = static_cast<i32>(*n);
            }
        }
        GIANT_ASSERT(d.flows_to[s] != k_drains_off,
                     "Priority-Flood leaves every inland sample a lower neighbour");
    }
    return d;
}

std::optional<BasinCurve> basin_curve(const HydroGrid& grid, usize seed) {
    GIANT_ASSERT(grid.heights.size() == grid.size(), "a grid's heights are width x height");
    if (seed >= grid.size() || !ground(grid, seed)) {
        return std::nullopt;
    }
    const double cell_area = grid.spacing * grid.spacing;
    BasinCurve curve;
    std::vector<u8> seen(grid.size(), 0);
    LowestFirst open;
    open.push({grid.heights[seed], static_cast<u32>(seed)});
    seen[seed] = 1;
    float level = grid.heights[seed];
    double area = 0.0;
    double volume = 0.0;
    curve.levels.push_back(level);
    curve.area.push_back(0.0);
    curve.volume.push_back(0.0);
    while (!open.empty()) {
        const auto [h, c] = open.top();
        open.pop();
        if (h < level) {
            curve.spill = static_cast<i32>(c); // lower ground beside the pool: it runs out here
            break;
        }
        if (h > level) {
            volume += area * (static_cast<double>(h) - level);
            level = h;
            curve.levels.push_back(level);
            curve.area.push_back(area);
            curve.volume.push_back(volume);
        }
        if (outlet(grid, c)) {
            curve.spill = k_drains_off; // reaches the grid's edge: it runs off here
            break;
        }
        area += cell_area;
        curve.area.back() = area;
        for (u32 k = 0; k < 8; ++k) {
            const auto n = neighbour(grid, c, k);
            if (n && !seen[*n]) {
                seen[*n] = 1; // outlet() above means every neighbour has ground
                open.push({grid.heights[*n], static_cast<u32>(*n)});
            }
        }
    }
    // The last level's area is what stands at it before spilling.
    return curve;
}

float level_for_volume(const BasinCurve& curve, double volume) {
    GIANT_ASSERT(!curve.levels.empty(), "a basin curve has its seed's level");
    if (!(volume > 0.0)) {
        return curve.levels.front();
    }
    const auto it = std::upper_bound(curve.volume.begin(), curve.volume.end(), volume);
    if (it == curve.volume.end()) {
        return curve.spill_level();
    }
    const usize k = static_cast<usize>(it - curve.volume.begin()); // volume[k - 1] <= v < volume[k]
    const double v0 = curve.volume[k - 1];
    const double t = (volume - v0) / (curve.volume[k] - v0);
    return static_cast<float>(curve.levels[k - 1] +
                              t * (static_cast<double>(curve.levels[k]) - curve.levels[k - 1]));
}

double volume_at_level(const BasinCurve& curve, float level) {
    GIANT_ASSERT(!curve.levels.empty(), "a basin curve has its seed's level");
    if (!(level > curve.levels.front())) {
        return 0.0;
    }
    const auto it = std::upper_bound(curve.levels.begin(), curve.levels.end(), level);
    if (it == curve.levels.end()) {
        return curve.capacity();
    }
    const usize k =
        static_cast<usize>(it - curve.levels.begin()); // levels[k - 1] <= level < levels[k]
    // Between two levels the flooded area is that of the lower one.
    return curve.volume[k - 1] +
           curve.area[k - 1] * (static_cast<double>(level) - curve.levels[k - 1]);
}

void pool_depths(const HydroGrid& grid, std::span<const Pool> pools, std::vector<float>& depth) {
    GIANT_ASSERT(grid.heights.size() == grid.size(), "a grid's heights are width x height");
    depth.resize(grid.size(), 0.0f);
    std::vector<u8> seen(grid.size(), 0);
    std::vector<usize> stack;
    for (const Pool& pool : pools) {
        if (pool.seed >= grid.size() || !(grid.heights[pool.seed] < pool.level)) {
            continue; // no ground, dry or not a number
        }
        std::fill(seen.begin(), seen.end(), u8{0});
        stack.assign(1, pool.seed);
        seen[pool.seed] = 1;
        while (!stack.empty()) {
            const usize c = stack.back();
            stack.pop_back();
            depth[c] = std::max(depth[c], pool.level - grid.heights[c]);
            for (u32 k = 0; k < 8; ++k) {
                const auto n = neighbour(grid, c, k);
                if (n && !seen[*n] && grid.heights[*n] < pool.level) {
                    seen[*n] = 1;
                    stack.push_back(*n);
                }
            }
        }
    }
}

std::vector<double> route_flow(const HydroGrid& grid, const Drainage& drainage,
                               std::span<const WaterSource> sources) {
    GIANT_ASSERT(drainage.flows_to.size() == grid.size(), "drainage is of this grid");
    std::vector<double> flow(grid.size(), 0.0);
    for (const WaterSource& source : sources) {
        if (source.sample < grid.size() && ground(grid, source.sample) && source.flow > 0.0) {
            flow[source.sample] += source.flow;
        }
    }
    for (const u32 s : drainage.order) {
        if (drainage.flows_to[s] != k_drains_off) {
            flow[static_cast<usize>(drainage.flows_to[s])] += flow[s];
        }
    }
    return flow;
}

double manning_depth(double flow, double width, double slope, double n) {
    if (!(flow > 0.0) || !(width > 0.0) || !(n > 0.0)) {
        return 0.0;
    }
    const double s = std::max(slope, 1e-4);
    return std::pow(flow * n / (width * std::sqrt(s)), 0.6);
}

double river_width(double flow) {
    return std::max(1.0, 3.0 * std::sqrt(std::max(flow, 0.0)));
}

RiverNetwork::RiverNetwork(std::vector<Reach> reaches) : m_reaches(std::move(reaches)) {
    const usize n = m_reaches.size();
    m_local.assign(n, 0.0);
    m_held.assign(n, std::numeric_limits<double>::quiet_NaN());
    m_flow.assign(n, 0.0);
    std::vector<u32> above(n, 0); // reaches running into each
    for (usize r = 0; r < n; ++r) {
        m_flow[r] = std::max(m_reaches[r].base_flow, 0.0);
        m_local[r] = m_flow[r];
        const i32 next = m_reaches[r].next;
        GIANT_ASSERT(next == k_drains_off || (next >= 0 && static_cast<usize>(next) < n),
                     "a reach runs into one of the network's");
        if (next != k_drains_off) {
            ++above[static_cast<usize>(next)];
        }
    }
    for (usize r = 0; r < n; ++r) {
        if (m_reaches[r].next != k_drains_off) {
            m_local[static_cast<usize>(m_reaches[r].next)] -= m_flow[r];
        }
    }
    for (double& local : m_local) {
        local = std::max(local, 0.0);
    }
    // Upstream first (Kahn's order over "runs into").
    m_order.reserve(n);
    for (usize r = 0; r < n; ++r) {
        if (above[r] == 0) {
            m_order.push_back(static_cast<u32>(r));
        }
    }
    for (usize k = 0; k < m_order.size(); ++k) {
        const i32 next = m_reaches[m_order[k]].next;
        if (next != k_drains_off && --above[static_cast<usize>(next)] == 0) {
            m_order.push_back(static_cast<u32>(next));
        }
    }
    GIANT_ASSERT(m_order.size() == n, "a river never runs in a loop");
}

double RiverNetwork::depth(usize r) const {
    const Reach& reach = m_reaches[r];
    return manning_depth(m_flow[r], reach.width, reach.slope());
}

void RiverNetwork::hold_inflow(usize r, double flow) {
    m_held[r] = std::max(flow, 0.0);
}

void RiverNetwork::release_inflow(usize r) {
    m_held[r] = std::numeric_limits<double>::quiet_NaN();
}

void RiverNetwork::step(double seconds) {
    if (!(seconds > 0.0)) {
        return;
    }
    std::vector<double> in(m_reaches.size(), 0.0);
    for (usize r = 0; r < m_reaches.size(); ++r) {
        in[r] = std::isnan(m_held[r]) ? m_local[r] : m_held[r];
    }
    for (const u32 r : m_order) {
        const Reach& reach = m_reaches[r];
        // The wave moves at 5/3 of the water's speed: that of the larger of
        // what comes in and what flows now, so water reaching a dry bed
        // runs on at its own speed. Never under a hundredth of the settled
        // flow or a litre a second (a dry reach still takes water in).
        const double q = std::max({in[r], m_flow[r], 0.01 * reach.base_flow, 1e-3});
        const double d = manning_depth(q, reach.width, reach.slope());
        const double speed = d > 0.0 ? q / (reach.width * d) : 0.0;
        const double celerity = (5.0 / 3.0) * speed;
        const double travel = celerity > 0.0 ? reach.length / celerity : 0.0;
        const double take = travel > 0.0 ? 1.0 - std::exp(-seconds / travel) : 1.0;
        m_flow[r] += (in[r] - m_flow[r]) * take;
        if (reach.next != k_drains_off) {
            in[static_cast<usize>(reach.next)] += m_flow[r];
        }
    }
}

RiverNetwork river_network(const HydroGrid& grid, const Drainage& drainage,
                           std::span<const double> flow, double min_flow) {
    GIANT_ASSERT(flow.size() == grid.size() && drainage.flows_to.size() == grid.size(),
                 "flow and drainage are of this grid");
    const auto river = [&](usize s) { return ground(grid, s) && flow[s] >= min_flow; };
    std::vector<u8> donors(grid.size(),
                           0); // river samples flowing in (capped: 2 means "two or more")
    for (const u32 s : drainage.order) {
        if (river(s) && drainage.flows_to[s] != k_drains_off) {
            u8& n = donors[static_cast<usize>(drainage.flows_to[s])];
            n = static_cast<u8>(std::min<u32>(n + 1u, 2u));
        }
    }
    const auto head = [&](usize s) { return river(s) && donors[s] != 1; };
    std::vector<i32> reach_of_head(grid.size(), k_drains_off);
    std::vector<Reach> reaches;
    for (const u32 s : drainage.order) { // highest first: reaches above come before the ones below
        if (head(s)) {
            reach_of_head[s] = static_cast<i32>(reaches.size());
            reaches.emplace_back();
        }
    }
    for (const u32 s : drainage.order) {
        if (!head(s)) {
            continue;
        }
        Reach& reach = reaches[static_cast<usize>(reach_of_head[s])];
        usize c = s;
        while (true) {
            reach.samples.push_back(static_cast<u32>(c));
            const i32 to = drainage.flows_to[c];
            if (to == k_drains_off) {
                break;
            }
            const usize t = static_cast<usize>(to);
            const bool side =
                (t % grid.width == c % grid.width) || (t / grid.width == c / grid.width);
            reach.length += side ? grid.spacing : grid.spacing * std::sqrt(2.0);
            if (head(t)) {
                reach.next = reach_of_head[t];
                reach.drop = static_cast<double>(drainage.filled[s]) - drainage.filled[t];
                break;
            }
            c = t;
        }
        if (reach.next == k_drains_off) {
            reach.drop =
                static_cast<double>(drainage.filled[s]) - drainage.filled[reach.samples.back()];
            if (reach.length == 0.0) {
                reach.length =
                    grid.spacing; // one sample at the edge: it still runs a sample's length
            }
        }
        reach.base_flow = flow[reach.samples.back()];
        reach.width = river_width(reach.base_flow);
    }
    return RiverNetwork(std::move(reaches));
}

} // namespace giant::world
