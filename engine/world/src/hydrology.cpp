#include "giant/world/hydrology.h"

#include "giant/core/assert.h"
#include "giant/world/water.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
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
    GIANT_ASSERT(static_cast<u64>(tiles_x) * n * tiles_z * n <=
                     static_cast<u64>(std::numeric_limits<i32>::max()),
                 "hydro_grid: at most 2^31 - 1 samples");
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
    GIANT_ASSERT(grid.size() <= static_cast<usize>(std::numeric_limits<i32>::max()),
                 "at most 2^31 - 1 samples");
    for (const float h : grid.heights) {
        GIANT_ASSERT(std::isnan(h) || std::isfinite(h), "a grid's heights are finite or NaN");
    }
    Drainage d;
    d.filled = grid.heights;
    d.flows_to.assign(grid.size(), k_drains_off);
    d.order.reserve(grid.size());
    std::vector<i32> reached_from(grid.size(), k_drains_off);
    std::vector<u8> closed(grid.size(), 0);
    std::vector<u8> is_outlet(grid.size(), 0);
    std::vector<Entry> heap;
    heap.reserve(grid.size() / 4 + 16);
    LowestFirst open(std::greater<Entry>{}, std::move(heap));
    for (usize s = 0; s < grid.size(); ++s) {
        if (ground(grid, s) && outlet(grid, s)) {
            is_outlet[s] = 1;
            closed[s] = 1;
            open.push({d.filled[s], static_cast<u32>(s)});
        }
    }
    // Priority-Flood: each sample is reached from one popped before it and
    // raised to it where lower (a pit filled to its spill), so the pops come
    // lowest first and each sample's flood parent comes before it.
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
            reached_from[*n] = static_cast<i32>(c);
            d.filled[*n] = std::max(d.filled[*n], d.filled[c]);
            open.push({d.filled[*n], static_cast<u32>(*n)});
        }
    }
    std::reverse(d.order.begin(), d.order.end());
    // The steepest strictly lower neighbour (popped earlier), else the
    // flood parent (popped earlier), else (an outlet) off the grid: each
    // sample flows to one before it in the pops, so it ends at an outlet.
    for (const u32 s : d.order) {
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
        if (d.flows_to[s] == k_drains_off && !is_outlet[s]) {
            d.flows_to[s] = reached_from[s];
        }
        GIANT_ASSERT(d.flows_to[s] != k_drains_off || is_outlet[s],
                     "every inland sample has a way out");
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

namespace {

// Calls `visit(sample)` for each sample the water at `pool.level` from
// its seed covers (lower than the level, joined through any of their eight
// neighbours), using `seen` (grid.size(), all 0; left all 0) and `stack`.
template <typename Visit>
void flood(const HydroGrid& grid, const Pool& pool, std::vector<u8>& seen,
           std::vector<usize>& stack, std::vector<usize>& flooded, Visit&& visit) {
    if (pool.seed >= grid.size() || !(grid.heights[pool.seed] < pool.level)) {
        return; // no ground, dry or not a number
    }
    stack.assign(1, pool.seed);
    flooded.assign(1, pool.seed);
    seen[pool.seed] = 1;
    while (!stack.empty()) {
        const usize c = stack.back();
        stack.pop_back();
        visit(c);
        for (u32 k = 0; k < 8; ++k) {
            const auto n = neighbour(grid, c, k);
            if (n && !seen[*n] && grid.heights[*n] < pool.level) {
                seen[*n] = 1;
                stack.push_back(*n);
                flooded.push_back(*n);
            }
        }
    }
    for (const usize f : flooded) {
        seen[f] = 0;
    }
}

} // namespace

void pool_depths(const HydroGrid& grid, std::span<const Pool> pools, std::vector<float>& depth) {
    GIANT_ASSERT(grid.heights.size() == grid.size(), "a grid's heights are width x height");
    depth.assign(grid.size(), 0.0f);
    std::vector<u8> seen(grid.size(), 0);
    std::vector<usize> stack;
    std::vector<usize> flooded; // the samples this pool marked, unmarked after it
    for (const Pool& pool : pools) {
        flood(grid, pool, seen, stack, flooded,
              [&](usize c) { depth[c] = std::max(depth[c], pool.level - grid.heights[c]); });
    }
}

std::vector<u32> pool_extent(const HydroGrid& grid, const Pool& pool) {
    GIANT_ASSERT(grid.heights.size() == grid.size(), "a grid's heights are width x height");
    std::vector<u8> seen(grid.size(), 0);
    std::vector<usize> stack, flooded;
    std::vector<u32> out;
    flood(grid, pool, seen, stack, flooded, [&](usize c) { out.push_back(static_cast<u32>(c)); });
    return out;
}

std::vector<double> route_flow(const HydroGrid& grid, const Drainage& drainage,
                               std::span<const WaterSource> sources) {
    GIANT_ASSERT(drainage.flows_to.size() == grid.size(), "drainage is of this grid");
    std::vector<double> flow(grid.size(), 0.0);
    for (const WaterSource& source : sources) {
        if (source.sample < grid.size() && ground(grid, source.sample) && source.flow > 0.0 &&
            std::isfinite(source.flow)) {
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
    m_own_inflow.assign(n, 0.0);
    m_held.assign(n, std::numeric_limits<double>::quiet_NaN());
    m_flow.assign(n, 0.0);
    m_inflow.assign(n, 0.0);
    std::vector<u32> above(n, 0); // reaches running into each
    for (usize r = 0; r < n; ++r) {
        m_flow[r] = std::max(m_reaches[r].base_flow, 0.0);
        m_own_inflow[r] = m_flow[r];
        const i32 next = m_reaches[r].next;
        GIANT_ASSERT(next == k_drains_off || (next >= 0 && static_cast<usize>(next) < n),
                     "a reach runs into one of the network's");
        if (next != k_drains_off) {
            ++above[static_cast<usize>(next)];
        }
    }
    for (usize r = 0; r < n; ++r) {
        if (m_reaches[r].next != k_drains_off) {
            m_own_inflow[static_cast<usize>(m_reaches[r].next)] -= m_flow[r];
        }
    }
    for (double& local : m_own_inflow) {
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

double RiverNetwork::flow(usize r) const {
    GIANT_ASSERT(r < m_flow.size(), "a reach of this network");
    return m_flow[r];
}

double RiverNetwork::depth(usize r) const {
    GIANT_ASSERT(r < m_reaches.size(), "a reach of this network");
    const Reach& reach = m_reaches[r];
    return manning_depth(m_flow[r], reach.width, reach.slope());
}

void RiverNetwork::hold_inflow(usize r, double flow) {
    GIANT_ASSERT(r < m_held.size(), "a reach of this network");
    m_held[r] = flow > 0.0 ? flow : 0.0; // not a number: none
}

void RiverNetwork::release_inflow(usize r) {
    GIANT_ASSERT(r < m_held.size(), "a reach of this network");
    m_held[r] = std::numeric_limits<double>::quiet_NaN();
}

void RiverNetwork::step(double seconds) {
    if (!(seconds > 0.0)) {
        return;
    }
    std::copy(m_own_inflow.begin(), m_own_inflow.end(), m_inflow.begin());
    for (const u32 r : m_order) {
        // All that comes in: its own and the reaches' above (added as they
        // stepped), unless held.
        const double in = std::isnan(m_held[r]) ? m_inflow[r] : m_held[r];
        const Reach& reach = m_reaches[r];
        // The wave moves at 5/3 of the water's speed: that of the larger of
        // what comes in and what flows now, so water reaching a dry bed
        // runs on at its own speed. Never under a hundredth of the settled
        // flow or a litre a second (a dry reach still takes water in).
        const double q = std::max({in, m_flow[r], 0.01 * reach.base_flow, 1e-3});
        const double d = manning_depth(q, reach.width, reach.slope());
        const double speed = d > 0.0 ? q / (reach.width * d) : 0.0;
        const double celerity = (5.0 / 3.0) * speed;
        const double travel = celerity > 0.0 ? reach.length / celerity : 0.0;
        const double take = travel > 0.0 ? 1.0 - std::exp(-seconds / travel) : 1.0;
        m_flow[r] += (in - m_flow[r]) * take;
        if (reach.next != k_drains_off) {
            m_inflow[static_cast<usize>(reach.next)] += m_flow[r];
        }
    }
}

RiverNetwork river_network(const HydroGrid& grid, const Drainage& drainage,
                           std::span<const double> flow, double min_flow) {
    GIANT_ASSERT(flow.size() == grid.size() && drainage.flows_to.size() == grid.size(),
                 "flow and drainage are of this grid");
    GIANT_ASSERT(min_flow > 0.0, "a river carries some flow");
    const auto river = [&](usize s) { return ground(grid, s) && flow[s] >= min_flow; };
    // River samples flowing into each (capped: 2 means "two or more").
    std::vector<u8> donors(grid.size(), 0);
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

namespace {

struct Corner {
    i64 a = 0;
    i64 b = 0;
    bool operator==(const Corner&) const = default;
};

// Douglas-Peucker on the open chain points[from..to] (both kept): marks
// the points to keep in `keep`.
void simplify(const std::vector<WaterPoint>& points, usize from, usize to, double tolerance,
              std::vector<u8>& keep) {
    std::vector<std::pair<usize, usize>> spans{{from, to}};
    while (!spans.empty()) {
        const auto [lo, hi] = spans.back();
        spans.pop_back();
        if (hi <= lo + 1) {
            continue;
        }
        const double ax = points[lo].x, az = points[lo].z;
        const double dx = points[hi].x - ax, dz = points[hi].z - az;
        const double length = std::sqrt(dx * dx + dz * dz);
        double farthest = -1.0;
        usize at = lo;
        for (usize k = lo + 1; k < hi; ++k) {
            const double px = points[k].x - ax, pz = points[k].z - az;
            const double off =
                length > 0.0 ? std::abs(px * dz - pz * dx) / length : std::sqrt(px * px + pz * pz);
            if (off > farthest) {
                farthest = off;
                at = k;
            }
        }
        if (farthest > tolerance) {
            keep[at] = 1;
            spans.push_back({lo, at});
            spans.push_back({at, hi});
        }
    }
}

} // namespace

std::vector<WaterPoint> basin_outline(const HydroGrid& grid, const Pool& pool, double tolerance,
                                      usize max_points) {
    GIANT_ASSERT(grid.heights.size() == grid.size(), "a grid's heights are width x height");
    GIANT_ASSERT(max_points >= 3, "an outline has 3 points or more");
    GIANT_ASSERT(grid.spacing > 0.0, "samples are some way apart");
    const std::vector<u32> extent = pool_extent(grid, pool);
    if (extent.empty()) {
        return {};
    }
    std::vector<u8> wet(grid.size(), 0);
    for (const u32 c : extent) {
        wet[c] = 1;
    }
    const auto wet_at = [&](i64 i, i64 j) {
        return i >= 0 && j >= 0 && i < static_cast<i64>(grid.width) &&
               j < static_cast<i64>(grid.height) &&
               wet[grid.index(static_cast<u32>(i), static_cast<u32>(j))];
    };
    // Each wet square's sides with no wet square beside them, anticlockwise
    // (the water on the left), filed by their first corner.
    struct Edge {
        Corner from, to;
        bool used = false;
    };
    std::vector<Edge> edges;
    for (const u32 s : extent) {
        const i64 i = static_cast<i64>(s % grid.width), j = static_cast<i64>(s / grid.width);
        if (!wet_at(i, j - 1))
            edges.push_back({{i, j}, {i + 1, j}});
        if (!wet_at(i + 1, j))
            edges.push_back({{i + 1, j}, {i + 1, j + 1}});
        if (!wet_at(i, j + 1))
            edges.push_back({{i + 1, j + 1}, {i, j + 1}});
        if (!wet_at(i - 1, j))
            edges.push_back({{i, j + 1}, {i, j}});
    }
    if (edges.empty()) {
        return {};
    }
    const auto key = [&](const Corner& c) {
        return static_cast<u64>(c.b) * (grid.width + 2ull) + static_cast<u64>(c.a);
    };
    std::unordered_map<u64, std::array<u32, 2>>
        leaving; // at most two sides leave a corner (where squares touch at it)
    for (u32 e = 0; e < edges.size(); ++e) {
        auto [it, added] = leaving.try_emplace(key(edges[e].from), std::array<u32, 2>{e, e});
        if (!added) {
            it->second[1] = e;
        }
    }
    // Each loop of sides; where two leave a corner, the rightmost turn, so
    // squares meeting only at a corner stay one shore (the flood joins them).
    std::vector<Corner> best;
    double best_area = 0.0;
    std::vector<Corner> loop;
    for (u32 first = 0; first < edges.size(); ++first) {
        if (edges[first].used) {
            continue;
        }
        loop.clear();
        u32 e = first;
        while (!edges[e].used) {
            edges[e].used = true;
            loop.push_back(edges[e].from);
            const i64 dx = edges[e].to.a - edges[e].from.a, dz = edges[e].to.b - edges[e].from.b;
            const auto& next = leaving.at(key(edges[e].to));
            u32 pick = next[0];
            if (next[1] != next[0]) {
                const auto turn = [&](u32 n) { // 0 right, 1 straight, 2 left
                    const i64 nx = edges[n].to.a - edges[n].from.a,
                              nz = edges[n].to.b - edges[n].from.b;
                    if (nx == dz && nz == -dx)
                        return 0;
                    if (nx == dx && nz == dz)
                        return 1;
                    return 2;
                };
                const bool a_free = !edges[next[0]].used, b_free = !edges[next[1]].used;
                if (a_free && b_free) {
                    pick = turn(next[0]) <= turn(next[1]) ? next[0] : next[1];
                } else {
                    pick = a_free ? next[0] : next[1];
                }
            }
            e = pick;
        }
        double area = 0.0;
        for (usize k = 0; k < loop.size(); ++k) {
            const Corner& p = loop[k];
            const Corner& q = loop[(k + 1) % loop.size()];
            area += static_cast<double>(p.a * q.b - q.a * p.b);
        }
        if (area > best_area) {
            best_area = area;
            best = loop;
        }
    }
    // Corners where the shore turns, in metres; one it passes twice (where
    // squares meet only at a corner) is moved a hair out of its turn each
    // time, so the shore never touches itself.
    std::unordered_map<u64, u32> visits;
    for (const Corner& c : best) {
        ++visits[key(c)];
    }
    const double nudge = 1e-3 * grid.spacing;
    std::vector<WaterPoint> points;
    for (usize k = 0; k < best.size(); ++k) {
        const Corner& prev = best[(k + best.size() - 1) % best.size()];
        const Corner& here = best[k];
        const Corner& next = best[(k + 1) % best.size()];
        const i64 ix = here.a - prev.a, iz = here.b - prev.b; // the way in
        const i64 ox = next.a - here.a, oz = next.b - here.b; // the way out
        if (ix * oz == iz * ox) {
            continue; // straight on
        }
        WaterPoint p{grid.origin_x + (static_cast<double>(here.a) - 0.5) * grid.spacing,
                     grid.origin_z + (static_cast<double>(here.b) - 0.5) * grid.spacing};
        if (visits[key(here)] > 1) {
            // Out of the turn (the right of both ways: (z, -x) of each), so
            // the two passes part across the dry corner between them.
            p.x += nudge * static_cast<double>(iz + oz);
            p.z += nudge * static_cast<double>(-ix - ox);
        }
        points.push_back(p);
    }
    if (points.size() < 3) {
        return {};
    }
    // Simplified (Douglas-Peucker, closed at the point farthest from the
    // first): the least tolerance from `tolerance` up that fits max_points,
    // then less again while the result crosses itself, then more.
    usize far = 0;
    double farthest = -1.0;
    for (usize k = 0; k < points.size(); ++k) {
        const double dx = points[k].x - points[0].x, dz = points[k].z - points[0].z;
        if (dx * dx + dz * dz > farthest) {
            farthest = dx * dx + dz * dz;
            far = k;
        }
    }
    std::vector<WaterPoint> ring = points;
    ring.push_back(points[0]);
    const auto simplified = [&](double tol) {
        if (!(tol > 0.0)) {
            return points;
        }
        std::vector<u8> keep(ring.size(), 0);
        keep[0] = keep[far] = keep[ring.size() - 1] = 1;
        simplify(ring, 0, far, tol, keep);
        simplify(ring, far, ring.size() - 1, tol, keep);
        std::vector<WaterPoint> out;
        for (usize k = 0; k + 1 < ring.size(); ++k) {
            if (keep[k]) {
                out.push_back(ring[k]);
            }
        }
        return out;
    };
    const auto good = [&](const std::vector<WaterPoint>& out) {
        return out.size() >= 3 && out.size() <= max_points && !shore_crosses_itself(out);
    };
    double tol = std::max(tolerance, 0.0);
    for (int k = 0; k < 64 && simplified(tol).size() > max_points; ++k) {
        tol = std::max(tol * 2.0, 0.25 * grid.spacing);
    }
    for (double less = tol; less >= 0.01 * grid.spacing; less *= 0.5) {
        if (auto out = simplified(less); good(out)) {
            return out;
        }
    }
    if (auto out = simplified(0.0); good(out)) {
        return out;
    }
    for (int k = 0; k < 16; ++k) {
        tol = std::max(tol * 2.0, 0.25 * grid.spacing);
        if (auto out = simplified(tol); good(out)) {
            return out;
        }
    }
    return {};
}

std::vector<RiverPoint> river_path(const HydroGrid& grid, const Drainage& drainage,
                                   const RiverNetwork& river, usize r, double step) {
    GIANT_ASSERT(r < river.size(), "a reach of this network");
    const Reach& reach = river.reaches()[r];
    std::vector<u32> samples = reach.samples;
    if (reach.next != k_drains_off) {
        samples.push_back(river.reaches()[static_cast<usize>(reach.next)].samples.front());
    }
    if (samples.size() < 2) {
        return {};
    }
    const double depth = river.depth(r);
    struct Here {
        double x, z, along;
        float level;
    };
    std::vector<Here> line(samples.size());
    for (usize k = 0; k < samples.size(); ++k) {
        const u32 s = samples[k];
        const double x = grid.origin_x + static_cast<double>(s % grid.width) * grid.spacing;
        const double z = grid.origin_z + static_cast<double>(s / grid.width) * grid.spacing;
        const float level = static_cast<float>(drainage.filled[s] + depth);
        line[k] = {x, z, 0.0, level};
    }
    // Smoothed (the ends kept), then measured along.
    std::vector<Here> smooth = line;
    for (usize k = 1; k + 1 < line.size(); ++k) {
        smooth[k].x = (line[k - 1].x + 2.0 * line[k].x + line[k + 1].x) * 0.25;
        smooth[k].z = (line[k - 1].z + 2.0 * line[k].z + line[k + 1].z) * 0.25;
    }
    for (usize k = 1; k < smooth.size(); ++k) {
        smooth[k].along = smooth[k - 1].along +
                          std::hypot(smooth[k].x - smooth[k - 1].x, smooth[k].z - smooth[k - 1].z);
    }
    double every = std::max(step, grid.spacing);
    while (smooth.back().along / every + 2.0 > static_cast<double>(k_max_water_points)) {
        every *= 2.0;
    }
    const float width = static_cast<float>(std::clamp(reach.width, 0.5, 2000.0));
    std::vector<RiverPoint> path;
    double last_along = 0.0;
    for (usize k = 0; k + 1 < smooth.size(); ++k) {
        if (path.empty() || smooth[k].along >= last_along + every) {
            path.push_back({smooth[k].x, smooth[k].z, width, smooth[k].level});
            last_along = smooth[k].along;
        }
    }
    // The end always (where the river below begins); a point just before
    // it gives way to it.
    const Here& end = smooth.back();
    if (path.size() >= 2 && end.along - last_along < 0.5 * every) {
        path.pop_back();
    }
    path.push_back({end.x, end.z, width, end.level});
    return path.size() >= 2 ? path : std::vector<RiverPoint>{};
}

} // namespace giant::world
