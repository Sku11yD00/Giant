#include "giant/nav/nav.h"

#include "solids.h"

#include "giant/world/water.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <functional>
#include <cstdint>
#include <limits>

namespace giant::nav {

namespace {

constexpr float k_nan = std::numeric_limits<float>::quiet_NaN();
constexpr usize k_walled_in = 2048; // samples the ground reached from a search's end is looked over for an enclosure (about 22 m x 22 m)
constexpr u8 k_unsure = 64; // NavTile::walkable
constexpr u8 k_flight = 128;
constexpr float k_side_step = 0.26f; // metres: a stair's step is lower
constexpr float k_high_step = 0.31f; // ... and that of a flight of high ones
constexpr float k_even = 1e-3f; // metres: two treads of 0.2 are a step of 0.4 however their sum is rounded
constexpr u32 k_flood_after = 4096; // samples searched without reaching the end before that is looked at
constexpr u32 k_lookahead = 64; // samples a straight run is looked along when pulling the path straight
// The estimate to the end a hair over: among equal paths the one nearer the
// end is looked at first (far fewer samples on open ground), at most 0.1%
// longer than the shortest.
constexpr float k_tie_break = 1.001f;
constexpr u32 k_max_restarts = 16; // started again after a tile it read changed, at most
constexpr u32 k_coarse_walled = 256; // regions the ground reached from a long way's end is looked over for an enclosure
constexpr u64 k_coarse_work = 24; // samples' worth of work looking round one region is counted as
// How far off the straight line a long way's coarse search strays counts
// this much a metre: among the many equal ways over a grid, the one along
// the line (not a dog-leg hundreds of metres off it).
constexpr float k_coarse_line = 0.02f;
// In a corridor the estimate to the end counts double: the corridor bounds
// how far off the shortest way the search can go (a few metres either side),
// so it runs along it and does not look over all of it (on hills, where the
// climbs make every way longer than the estimate, twenty times the samples).
constexpr float k_corridor_weight = 2.0f;

// Whether a step is taken between two samples either way round (the search's
// move from `s` to `t` or from `t` to `s`; `a` and `b` the corners a diagonal
// move passes).
bool steps(const NavMap::Sample& a, const NavMap::Sample& b, float step) {
    return (a.deep && b.deep) || std::fabs(b.height - a.height) <= NavMap::step_between(a, b, step);
}
constexpr int k_di[8] = {1, -1, 0, 0, 1, 1, -1, -1};
constexpr int k_dj[8] = {0, 0, 1, -1, 1, -1, 1, -1};
// Whether something is between a sample and its neighbour in direction `d`, though one stands on both
// (NavTile::asides; no corner is cut there either: `a` and `b` as below).
bool apart(const NavMap::Sample& s, const NavMap::Sample& t, int d) {
    return (s.shut >> d & 1u) != 0 || (t.shut >> (d ^ 1) & 1u) != 0;
}
bool corner_aside(const NavMap::Sample& s, const NavMap::Sample& t, const NavMap::Sample& a, const NavMap::Sample& b) {
    return s.aside || t.aside || a.aside || b.aside;
}
// ... or a side one does not step over, on the way round either corner (`a`: along x from `s`; `b`: along z).
bool corner_apart(const NavMap::Sample& s, const NavMap::Sample& t, const NavMap::Sample& a, const NavMap::Sample& b, int d) {
    if ((s.shut | t.shut | a.shut | b.shut) == 0) return false;
    const int x = k_di[d] > 0 ? 0 : 1, z = k_dj[d] > 0 ? 2 : 3;
    return apart(s, a, x) || apart(s, b, z) || apart(a, t, z) || apart(b, t, x);
}
bool linked(const NavMap::Sample& s, const NavMap::Sample& t, const NavMap::Sample& a, const NavMap::Sample& b, int d, float step) {
    if (!s.walkable || !t.walkable || !steps(s, t, step)) return false;
    if (d < 4) return !apart(s, t, d);
    if (!a.walkable || !b.walkable || corner_aside(s, t, a, b) || corner_apart(s, t, a, b, d)) return false;
    return (steps(s, a, step) && steps(s, b, step)) || (steps(t, a, step) && steps(t, b, step));
}

u64 new_version() {
    static std::atomic<u64> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

float clean(float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; }

NavSettings cleaned(const NavSettings& s) {
    const NavSettings d;
    NavSettings c;
    c.max_slope_degrees = clean(s.max_slope_degrees, 0.0f, 89.0f, d.max_slope_degrees);
    c.step_height = clean(s.step_height, 0.0f, 10.0f, d.step_height) + k_even;
    c.clearance = clean(s.clearance, 0.1f, 100.0f, d.clearance);
    c.agent_radius = clean(s.agent_radius, 0.0f, 10.0f, d.agent_radius);
    c.wade_depth = clean(s.wade_depth, 0.05f, 100.0f, d.wade_depth);
    return c;
}

// How far the box reaches along world y from its centre.
float vertical_reach(const Obstacle& o) {
    const Vec3 x = rotate(o.rotation, Vec3{o.half.x, 0.0f, 0.0f});
    const Vec3 y = rotate(o.rotation, Vec3{0.0f, o.half.y, 0.0f});
    const Vec3 z = rotate(o.rotation, Vec3{0.0f, 0.0f, o.half.z});
    return std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y);
}

// Whether ground point (x, z) is within the box's footprint grown by `grow`
// (seen in its own frame, level through its centre).
bool over(const Obstacle& o, const Quat& back, double x, double z, float grow) {
    const Vec3 d{static_cast<float>(x - o.center.x), 0.0f, static_cast<float>(z - o.center.z)};
    const Vec3 l = rotate(back, d);
    // The box's own y may lie along the ground (a toppled box): every axis counts.
    return std::fabs(l.x) <= std::fabs(o.half.x) + grow && std::fabs(l.z) <= std::fabs(o.half.z) + grow &&
           std::fabs(l.y) <= std::fabs(o.half.y) + grow;
}

// An obstacle that is a box, with the samples its grown footprint covers.
struct Near {
    const Obstacle* o;
    Quat back;
    float top, bottom;
    u32 i0, i1, j0, j1;
};

// Marks (1) in `out` the samples of `ask` a box stands in the way of, from a step above where one stands
// (`height`) up to head room.
void block_by_boxes(const std::vector<Near>& boxes, world::CellCoord cell, const NavSettings& s, const std::vector<u8>& ask,
                    const std::vector<float>& height, std::vector<u8>& out, const std::vector<std::pair<u32, float>>& flights = {}) {
    for (const Near& o : boxes) {
        for (u32 j = o.j0; j <= o.j1; ++j) {
            for (u32 i = o.i0; i <= o.i1; ++i) {
                const usize k = usize{j} * k_nav_side + i;
                if (ask[k] == 0 || out[k] != 0) continue;
                const float g = height[k];
                if (!(o.top > g + s.step_height) || !(o.bottom < g + s.clearance)) continue;
                const DVec3 p = NavTile::sample_point(cell, i, j);
                // (On a steep flight its next treads are no farther off than they are high: TileSolids::set_flights.)
                const float up = o.top - g - s.step_height;
                const bool flight = !flights.empty() && up < k_flight_rise * s.agent_radius && among(flights, static_cast<u32>(k), g);
                if (over(*o.o, o.back, p.x, p.z, flight ? up / k_flight_rise : s.agent_radius)) out[k] = 1;
            }
        }
    }
}

// The block of a tile a sample is in: by its place in the tile, and by its place in the world.
u32 block_of(u32 i, u32 j) { return j / k_coarse_block * k_coarse_side + i / k_coarse_block; }
u32 block_at(i64 gi, i64 gj) {
    static_assert((k_nav_side & (k_nav_side - 1)) == 0); // (and so do the floors' numbers, 2^33 samples apart)
    return block_of(static_cast<u32>(gi & i64{k_nav_side - 1}), static_cast<u32>(gj & i64{k_nav_side - 1}));
}

bool at_edge(u32 k) {
    constexpr u32 n = k_nav_side;
    return k % n == 0 || k % n == n - 1 || k / n == 0 || k / n == n - 1;
}

// The flights of stairs so steep that from one sample to the next is more than a step (0.25 m up every 0.25 m along: two
// treads and half a metre): looked at tread by tread, whatever stands on whatever. k_flight_steps a sample at most.
class Flights {
public:
    void build(const NavTile& t, const world::Terrain& terrain, const std::vector<Near>& boxes, const TileSolids& solids, const NavSettings& s) {
        constexpr u32 n = k_nav_side;
        m_step = s.step_height;
        if (boxes.empty() && solids.empty()) return;
        // What is built to stand on over each sample (the ground: `each`).
        std::vector<std::pair<u32, float>> all;
        for (const Near& o : boxes) {
            for (u32 j = o.j0; j <= o.j1; ++j) {
                for (u32 i = o.i0; i <= o.i1; ++i) {
                    const DVec3 p = NavTile::sample_point(t.cell, i, j);
                    if (over(*o.o, o.back, p.x, p.z, 0.0f)) all.push_back({j * n + i, o.top});
                }
            }
        }
        for (u32 k = 0; k < n * n && !solids.empty(); ++k) {
            for (const TileSolids::Hit& hit : solids.over(k)) {
                if (hit.up && hit.flat) all.push_back({k, hit.y});
            }
        }
        std::sort(all.begin(), all.end());
        all.erase(std::unique(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first == b.first && b.second - a.second < 0.02f; }), all.end());
        std::vector<u32> first(usize{n} * n + 1, 0);
        for (const auto& [k, y] : all) ++first[k + 1];
        for (usize k = 1; k < first.size(); ++k) first[k] += first[k - 1];
        constexpr u32 k_parts = 10;
        // The ways looked along: from a sample to the next along +x or +z, and out over the tile's edge.
        struct Way {
            u32 k = 0, way = 0;
            bool out = false;
        };
        std::vector<Way> ways;
        const float most = k_flight_steps * s.step_height;
        const auto far_off = [&](float a, float b) { return std::fabs(a - b) > s.step_height && std::fabs(a - b) <= most; };
        const auto each = [&](u32 k, const auto& fn) { // (what there is over sample k, its ground too)
            for (u32 a = first[k]; a < first[k + 1]; ++a) fn(all[a].second, false);
            if (t.walkable[k] != 0 && std::isfinite(t.height[k])) fn(t.height[k], true);
        };
        for (u32 k = 0; k < n * n; ++k) {
            const bool some = first[k + 1] > first[k];
            for (u32 way = 0; way < 4; way += 2) {
                if (way == 0 ? k % n + 1 == n : k / n + 1 == n) continue;
                const u32 q = way == 0 ? k + 1 : k + n;
                if (!some && first[q + 1] == first[q]) continue;
                bool ask = false;
                each(k, [&](float a, bool bare) { each(q, [&](float b, bool bare_too) { ask = ask || (!(bare && bare_too) && far_off(a, b)); }); });
                if (ask) ways.push_back({k, way, false});
            }
            for (u32 way = 0; way < 4 && at_edge(k); ++way) {
                if ((way == 0 && k % n + 1 == n) || (way == 1 && k % n == 0) || (way == 2 && k / n + 1 == n) || (way == 3 && k / n == 0)) ways.push_back({k, way, true});
            }
        }
        const DVec3 corner{t.cell.x * world::k_cell_size, 0.0, t.cell.z * world::k_cell_size};
        const auto spot_of = [&](const Way& w, u32 p) { // (p tenths of the way there)
            const DVec3 a = NavTile::sample_point({0, 0}, w.k % n, w.k / n);
            const double on = k_nav_spacing * p / k_parts * (w.way % 2 == 0 ? 1.0 : -1.0);
            return TileSolids::Spot{static_cast<float>(a.x + (w.way < 2 ? on : 0.0)), static_cast<float>(a.z + (w.way < 2 ? 0.0 : on)), {}};
        };
        // What the boxes and solids have over them, `each_way` spots a way (`ways` are in the order of their samples; a way
        // reaches a sample past its own).
        const auto tops = [&](std::vector<TileSolids::Spot>& spots, usize each_way) {
            solids.tops(spots);
            for (const Near& o : boxes) {
                const u32 i0 = o.i0 > 0 ? o.i0 - 1 : 0, i1 = std::min(o.i1 + 1, n - 1);
                for (u32 j = o.j0 > 0 ? o.j0 - 1 : 0; j <= std::min(o.j1 + 1, n - 1); ++j) {
                    auto at = std::lower_bound(ways.begin(), ways.end(), j * n + i0, [](const Way& w, u32 k) { return w.k < k; });
                    for (; at != ways.end() && at->k <= j * n + i1; ++at) {
                        const usize w = static_cast<usize>(at - ways.begin());
                        for (usize p = w * each_way; p < (w + 1) * each_way; ++p) {
                            if (over(*o.o, o.back, corner.x + static_cast<double>(spots[p].x), corner.z + static_cast<double>(spots[p].z), 0.0f)) spots[p].tops.push_back(o.top);
                        }
                    }
                }
            }
        };
        // First in three places a way: a tread deep enough misses none of them, and without one between there and here no
        // way goes up (the side of every crate). Out over the edge at its end too: stairs may begin right behind it.
        std::vector<TileSolids::Spot> spots;
        constexpr u32 k_first[4] = {2, 5, 8, k_parts};
        spots.reserve(ways.size() * 4);
        for (const Way& w : ways) {
            for (const u32 p : k_first) spots.push_back(spot_of(w, p));
        }
        tops(spots, 4);
        {
            usize at = 0;
            std::erase_if(ways, [&](const Way& w) {
                const TileSolids::Spot* here = &spots[4 * at++];
                const std::vector<float>& end = here[3].tops;
                const u32 q = w.out ? w.k : w.way == 0 ? w.k + 1 : w.k + n;
                const float slope = 0.5f * (t.height[w.k] + t.height[q]); // (the ground's own; not a number: none)
                bool ask = false;
                const auto look = [&](float a, float b) {
                    if (ask || !far_off(a, b)) return;
                    const float low = std::min(a, b) + 0.1f, high = std::max(a, b) - 0.1f;
                    const auto between = [&](float y) { return y > low && y < high; };
                    ask = between(slope);
                    for (int p = 0; p < 3 && !ask; ++p) ask = std::any_of(here[p].tops.begin(), here[p].tops.end(), between);
                };
                each(w.k, [&](float a, bool bare) {
                    if (!w.out) {
                        each(q, [&](float b, bool) { look(a, b); });
                        return;
                    }
                    for (const float b : end) look(a, b);
                    // (Perhaps to the ground there; and what is too high beside a flight is told as well: shut_out.)
                    ask = ask || (!bare && (end.empty() || std::any_of(end.begin(), end.end(), [&](float b) { return far_off(a, b); })));
                });
                return !ask;
            });
        }
        if (ways.empty()) return;
        // What is stood on along each, every 5 cm.
        spots.clear();
        spots.reserve(ways.size() * k_parts);
        for (const Way& w : ways) {
            for (u32 p = 1; p <= k_parts; ++p) spots.push_back(spot_of(w, p));
        }
        tops(spots, k_parts);
        for (TileSolids::Spot& spot : spots) {
            const std::optional<double> ground = terrain.height_at(corner.x + static_cast<double>(spot.x), corner.z + static_cast<double>(spot.z));
            if (ground && std::isfinite(*ground)) spot.tops.push_back(static_cast<float>(*ground));
        }
        // Up along way `w` from `low` to `high`, each time on to the highest within a step: no step twice within 0.15 m
        // (planks leant on each other are no stairs).
        const auto up = [&](usize w, bool there, float low, float high) {
            float on = low;
            int rose = -k_deep;
            for (int p = 1; p < static_cast<int>(k_parts); ++p) {
                const int spot = there ? p : static_cast<int>(k_parts) - p;
                float next = -std::numeric_limits<float>::infinity();
                for (const float y : spots[w * k_parts + static_cast<usize>(spot) - 1].tops) {
                    if (y <= on + s.step_height) next = std::max(next, y);
                }
                if (!(next >= on - s.step_height)) continue; // (a gap between two treads)
                if (next > on + 0.1f) {
                    if (p - rose < k_deep) return false;
                    rose = p;
                }
                on = next;
            }
            return high - on <= s.step_height && on - low > 0.1f && (high - on <= 0.1f || static_cast<int>(k_parts) - rose >= k_deep);
        };
        for (usize w = 0; w < ways.size(); ++w) {
            const Way& way = ways[w];
            const auto look = [&](float a, float b) {
                if (!far_off(a, b)) return;
                const bool ok = a < b ? up(w, true, a, b) : up(w, false, b, a);
                if (way.out) {
                    (ok ? m_out : m_shut).push_back({way.k, a, way.way, b});
                } else if (ok) {
                    m_legs.push_back({way.k, a, way.way, b});
                    m_at.push_back({way.way == 0 ? way.k + 1 : way.k + n, b});
                }
                if (ok) m_at.push_back({way.k, a});
            };
            each(way.k, [&](float a, bool) {
                if (way.out) {
                    // (Not on to what lies under something there: the ground under a tread.)
                    const std::vector<float>& there = spots[(w + 1) * k_parts - 1].tops;
                    const auto room = [&](float b) { return std::none_of(there.begin(), there.end(), [&](float c) { return c > b + s.step_height && c < b + s.clearance; }); };
                    if (std::any_of(there.begin(), there.end(), [&](float b) { return std::fabs(a - b) <= s.step_height && room(b); })) return;
                    for (const float b : there) {
                        if (room(b)) look(a, b);
                    }
                } else {
                    each(way.way == 0 ? way.k + 1 : way.k + n, [&](float b, bool) { look(a, b); });
                }
            });
        }
        std::sort(m_at.begin(), m_at.end());
        m_at.erase(std::unique(m_at.begin(), m_at.end()), m_at.end());
    }
    bool empty() const { return m_at.empty(); }
    float step() const { return m_step; }
    // Every place one goes on from (sample, height).
    const std::vector<std::pair<u32, float>>& places() const { return m_at; }
    bool at(u32 k, float y) const { return among(m_at, k, y); }
    // Whether one goes from sample k at `y` to the one beside it, q, at `to`.
    bool climbed(u32 k, u32 q, float y, float to) const {
        if (m_legs.empty()) return false;
        if (q < k) return climbed(q, k, to, y);
        const u32 way = q == k + 1 ? 0u : 2u;
        return has(m_legs, k, way, y, to);
    }
    // ... and out over the tile's edge that way, to anything; or to nothing but what is too high or low.
    bool out(u32 k, float y) const { return any_way(m_out, k, y) != 0; }
    // What one goes on to over the tile's edge that way (nothing known: as high as here).
    float out_to(u32 k, u32 way, float y) const {
        for (auto it = from(m_out, k); it != m_out.end() && it->k == k; ++it) {
            if (it->way == way && std::fabs(it->y - y) < 0.02f) return it->to;
        }
        return y;
    }
    u32 shut_out(u32 k, float y) const { return any_way(m_shut, k, y) & ~any_way(m_out, k, y); }

private:
    static constexpr int k_deep = 3; // the least a tread is deep, 5 cm each
    struct Leg {
        u32 k = 0;
        float y = 0.0f;
        u32 way = 0;
        float to = 0.0f;
    };
    static std::vector<Leg>::const_iterator from(const std::vector<Leg>& legs, u32 k) {
        return std::lower_bound(legs.begin(), legs.end(), k, [](const Leg& a, u32 b) { return a.k < b; });
    }
    static bool has(const std::vector<Leg>& legs, u32 k, u32 way, float y, float to) {
        for (auto it = from(legs, k); it != legs.end() && it->k == k; ++it) {
            if (it->way == way && std::fabs(it->y - y) < 0.02f && std::fabs(it->to - to) < 0.02f) return true;
        }
        return false;
    }
    static u32 any_way(const std::vector<Leg>& legs, u32 k, float y) {
        u32 out = 0;
        for (auto it = from(legs, k); it != legs.end() && it->k == k; ++it) out |= std::fabs(it->y - y) < 0.02f ? 1u << it->way : 0u;
        return out;
    }
    std::vector<Leg> m_legs, m_out, m_shut; // each in the order of its samples
    std::vector<std::pair<u32, float>> m_at;
    float m_step = 0.0f;
};

// The samples of `in` reached from those of `from` without a step too high (nor through a thin wall:
// `walkable`, NavTile's), marked in `reached`.
void reach(const std::vector<u8>& in, const std::vector<u8>& walkable, const std::vector<float>& height, float step, std::vector<u32>& from, std::vector<u8>& reached, const Flights& flights) {
    constexpr u32 n = k_nav_side;
    while (!from.empty()) {
        const u32 k = from.back();
        from.pop_back();
        const u32 i = k % n, j = k / n;
        const auto shut = [&](u32 s, u32 way) { return (walkable[s] & 3) == 3 && (u32{walkable[s]} >> (2 + way) & 1u) != 0; };
        const auto look = [&](u32 q, u32 way) { // (+x, -x, +z, -z)
            if (in[q] == 0 || reached[q] != 0 || !(std::fabs(height[q] - height[k]) <= step || flights.climbed(k, q, height[k], height[q])) || shut(k, way) || shut(q, way ^ 1u)) return;
            reached[q] = 1;
            from.push_back(q);
        };
        if (i > 0) look(k - 1, 1);
        if (i + 1 < n) look(k + 1, 0);
        if (j > 0) look(k - n, 3);
        if (j + 1 < n) look(k + n, 2);
    }
}

// A doorway the samples' middles all miss is gone through beside them (NavTile::asides): of those blocked,
// something too near, the ones that alone join the ground on two sides.
void pass_beside(NavTile& t, const std::vector<Near>& near, const TileSolids& solids, const NavSettings& s, const std::vector<u8>& deep, std::vector<u8>& blocked, const Flights& flights, const OtherFloor& other = {}) {
    constexpr u32 n = k_nav_side;
    std::vector<u8> ask(usize{n} * n, 0), open(usize{n} * n, 0), joins;
    std::vector<u32> spots(usize{n} * n, 0);
    for (usize k = 0; k < ask.size(); ++k) {
        ask[k] = t.walkable[k] != 0 && blocked[k] == 1 && deep[k] == 0 ? 1 : 0;
        open[k] = t.walkable[k] != 0 && blocked[k] == 0 ? 1 : 0;
    }
    solids.block_spots(ask, t.height, spots);
    for (const Near& o : near) {
        for (u32 j = o.j0; j <= o.j1; ++j) {
            for (u32 i = o.i0; i <= o.i1; ++i) {
                const usize k = usize{j} * n + i;
                if (ask[k] == 0 || spots[k] == k_all_spots) continue;
                if (!(o.top > t.height[k] + s.step_height) || !(o.bottom < t.height[k] + s.clearance)) continue;
                const DVec3 p = NavTile::sample_point(t.cell, i, j);
                const float up = o.top - t.height[k] - s.step_height;
                const bool flight = up < k_flight_rise * s.agent_radius && flights.at(static_cast<u32>(k), t.height[k]);
                for (int q = 0; q < k_spots * k_spots; ++q) {
                    if (over(*o.o, o.back, p.x + spot_x(q), p.z + spot_z(q), flight ? up / k_flight_rise : s.agent_radius)) spots[k] |= 1u << q;
                }
            }
        }
    }
    for (usize k = 0; k < spots.size(); ++k) spots[k] = ask[k] != 0 ? k_all_spots & ~spots[k] : 0;
    const Climbed climbed = [&](u32 k, u32 q, float y, float to) { return flights.climbed(k, q, y, to); };
    find_joins(open, t.height, spots, s.step_height, joins, other, flights.empty() ? Climbed{} : climbed);
    for (u32 k = 0; k < n * n; ++k) {
        if (joins[k] == 0) continue;
        // Of its free spots, the one nearest their middle.
        double mx = 0.0, mz = 0.0;
        for (int q = 0; q < k_spots * k_spots; ++q) {
            if ((spots[k] >> q & 1u) == 0) continue;
            mx += spot_x(q);
            mz += spot_z(q);
        }
        const double count = std::popcount(spots[k]);
        int best = -1;
        double off = 0.0;
        for (int q = 0; q < k_spots * k_spots; ++q) {
            if ((spots[k] >> q & 1u) == 0) continue;
            const double d = std::hypot(spot_x(q) - mx / count, spot_z(q) - mz / count);
            if (best < 0 || d < off) {
                best = q;
                off = d;
            }
        }
        t.walkable[k] = static_cast<u8>(3u | shut_ways(spots[k]) << 2);
        blocked[k] = 0;
        t.asides.push_back({k, static_cast<float>(spot_x(best)), static_cast<float>(spot_z(best))});
    }
}

// The links' ends in a tile: the sample and the height, sorted.
using LinkEnds = std::vector<std::pair<u32, float>>;
// Whether a link starts or ends there: at sample k, stood on at `y` (set a little over it or under).
bool ends_at(const LinkEnds& ends, u32 k, float y) {
    constexpr float k_near = 1.0f;
    const auto it = std::lower_bound(ends.begin(), ends.end(), std::pair{k, y - k_near});
    return it != ends.end() && it->first == k && it->second <= y + k_near;
}

// What is stood on over and under a tile's own ground (NavTile::floors).
// (`lid`: whether the ground hangs over the sample, stood on so high, or too near beside it; `surface`: the water's, under
// which nothing deeper than wade_depth is stood on; `ends`: the links', got to by those.)
void add_floors(NavTile& t, const world::Terrain& terrain, const std::vector<Near>& near, const TileSolids& solids, const NavSettings& s, const std::function<bool(u32, float)>& lid, const std::vector<float>& surface, const LinkEnds& ends, const Flights& flights) {
    constexpr u32 n = k_nav_side;
    constexpr u32 k_none = ~0u;
    if (near.empty() && solids.empty()) return;
    // The surfaces over each sample that are not the tile's own, lowest first; of several a step apart the
    // highest (a tread on its string).
    struct Place {
        u32 k = 0;
        float y = 0.0f;
        u32 floor = 0;    // the one it is of (0: none yet)
        bool reached = false;
        bool wet = false; // under water one swims in
    };
    std::vector<Place> places;
    std::vector<std::pair<u32, float>> tops, undersides; // (undersides: the boxes', where there is water)
    for (const Near& o : near) {
        for (u32 j = o.j0; j <= o.j1; ++j) {
            for (u32 i = o.i0; i <= o.i1; ++i) {
                const u32 k = j * n + i;
                const bool top = !(std::fabs(o.top - t.height[k]) <= s.step_height), wet = surface[k] > o.bottom - s.clearance;
                if (!top && !wet) continue;
                const DVec3 p = NavTile::sample_point(t.cell, i, j);
                if (!over(*o.o, o.back, p.x, p.z, 0.0f)) continue;
                if (top) tops.push_back({k, o.top});
                if (wet) undersides.push_back({k, o.bottom});
            }
        }
    }
    if (!solids.empty()) {
        for (u32 k = 0; k < n * n; ++k) {
            for (const TileSolids::Hit& hit : solids.over(k)) {
                if (hit.up && hit.flat && !(std::fabs(hit.y - t.height[k]) <= s.step_height)) tops.push_back({k, hit.y});
            }
        }
    }
    if (tops.empty()) return;
    std::sort(tops.begin(), tops.end());
    // Whether there is a ceiling over it, under the water or so low over it that nobody stands between: a room, which
    // the water does not reach (sim's Impl::roofed) or stands in. (Not the open water under a bridge, nor a pool in a hall.)
    std::sort(undersides.begin(), undersides.end());
    const auto roofed = [&](u32 k, float y) {
        constexpr float k_room = 6.0f;
        const float low = y + s.clearance, high = std::min(y + k_room, surface[k] + s.clearance);
        if (t.height[k] >= low && t.height[k] <= high) return true;
        for (const TileSolids::Hit& hit : solids.empty() ? std::span<const TileSolids::Hit>{} : solids.over(k)) {
            if (hit.y >= low && hit.y <= high) return true;
        }
        const auto box = std::lower_bound(undersides.begin(), undersides.end(), std::pair{k, low});
        return box != undersides.end() && box->first == k && box->second <= high;
    };
    std::vector<u32> rooms; // under the water
    for (usize a = 0; a < tops.size();) {
        const auto [k, low] = tops[a];
        float y = low;
        while (a < tops.size() && tops[a].first == k && tops[a].second <= low + s.step_height) y = tops[a++].second;
        // (Under the ground: with head room up to it.)
        const float ground = t.height[k];
        if (y < ground && y + s.clearance > ground) continue;
        const bool under = surface[k] - y >= s.wade_depth, room = under && roofed(k, y);
        if (room) rooms.push_back(static_cast<u32>(places.size()));
        places.push_back({k, y, 0, false, under && !room});
    }
    std::vector<u32> first;
    const auto index = [&] {
        first.assign(usize{n} * n + 1, 0);
        for (const Place& p : places) ++first[p.k + 1];
        for (usize k = 1; k < first.size(); ++k) first[k] += first[k - 1];
    };
    index();
    // Of the surfaces over sample q which one steps on to from `y` over sample k beside it (k_none: none).
    const auto beside = [&](u32 k, u32 q, float y) {
        for (u32 a = first[q]; a < first[q + 1]; ++a) {
            if (std::fabs(places[a].y - y) <= s.step_height || flights.climbed(k, q, y, places[a].y)) return a;
        }
        return k_none;
    };
    const auto each_beside = [](u32 k, const auto& fn) { // (+x, -x, +z, -z)
        if (k % n + 1 < n) fn(k + 1, 0u);
        if (k % n > 0) fn(k - 1, 1u);
        if (k / n + 1 < n) fn(k + n, 2u);
        if (k / n > 0) fn(k - n, 3u);
    };
    // What lies in the water is swum over (a slab sunk in a lake), but for what hangs together with a room near by (the
    // stairs down to a cellar, open to the floor over it; not a wide deck a footbridge crosses).
    if (std::any_of(places.begin(), places.end(), [](const Place& p) { return p.wet; })) {
        constexpr u32 k_opening = 7; // how far one reaches from the ceiling, in samples (3.5 m)
        std::vector<u32> next;
        for (u32 off = 0; off < k_opening && !rooms.empty(); ++off, rooms.swap(next)) {
            next.clear();
            for (const u32 a : rooms) {
                const Place p = places[a];
                each_beside(p.k, [&](u32 q, u32) {
                    for (u32 b = first[q]; b < first[q + 1]; ++b) { // (a hair over a step too: no way is made by it)
                        if (!places[b].wet || std::fabs(places[b].y - p.y) > s.step_height + 0.05f) continue;
                        places[b].wet = false;
                        next.push_back(b);
                    }
                });
            }
        }
        std::erase_if(places, [&](const Place& p) { return p.wet && t.walkable[p.k] == 2; });
        index();
    }
    // What lies in the hill is no floor (a plane under the whole of a terrain): wide, the terrain over it, and nothing near
    // with an underside between the two, which a cave has, or a cellar. Else whoever is sent to height 0 on a hill is
    // sent there, and all of the hill is searched for the way down. (A small one is known to be closed round at once.)
    {
        constexpr usize k_wide = 1024, k_wide_at_edge = 256; // samples (256 and 64 m2; at the tile's edge it goes on in the next)
        constexpr float k_plinth = 1.5f;                     // metres over the ground a house's floor may be that is its cellar's ceiling
        constexpr u32 k_by_ceiling = 8;                      // samples past a ceiling (4 m: just behind a cave's mouth)
        std::vector<u8> in(places.size(), 0);                // in the ground; 2: looked at
        usize under = 0;
        for (usize a = 0; a < places.size(); ++a) {
            const Place& p = places[a];
            if (!(p.y < t.height[p.k])) continue;
            const DVec3 at = NavTile::sample_point(t.cell, p.k % n, p.k / n);
            const std::optional<double> ground = terrain.height_at(at.x, at.z);
            in[a] = ground && *ground > static_cast<double>(p.y + s.step_height) ? u8{1} : u8{0};
            under += in[a];
        }
        if (under > k_wide_at_edge) {
            std::vector<float> ceilings(usize{n} * n, -std::numeric_limits<float>::infinity()); // per sample the highest underside in the ground or just over it
            for (const Near& o : near) {
                for (u32 j = o.j0; j <= o.j1; ++j) {
                    for (u32 i = o.i0; i <= o.i1; ++i) {
                        float& highest = ceilings[j * n + i];
                        if (o.bottom <= highest || !(o.bottom < t.height[j * n + i] + k_plinth)) continue;
                        const DVec3 at = NavTile::sample_point(t.cell, i, j);
                        if (over(*o.o, o.back, at.x, at.z, 0.0f)) highest = o.bottom;
                    }
                }
            }
            for (u32 q = 0; q < n * n && !solids.empty(); ++q) {
                for (const TileSolids::Hit& hit : solids.over(q)) {
                    if ((!hit.up || hit.both) && hit.y < t.height[q] + k_plinth) ceilings[q] = std::max(ceilings[q], hit.y);
                }
            }
            std::vector<u32> part, by, next;
            std::vector<u8> away(places.size(), 0);
            for (u32 a = 0; a < static_cast<u32>(places.size()); ++a) {
                if (in[a] != 1) continue;
                part.assign(1, a);
                by.clear(); // (those under a ceiling)
                in[a] = 2;
                bool edge = false;
                for (usize at = 0; at < part.size(); ++at) {
                    const Place p = places[part[at]];
                    edge = edge || at_edge(p.k);
                    if (ceilings[p.k] > p.y + 0.1f) by.push_back(part[at]);
                    each_beside(p.k, [&](u32 q, u32) {
                        const u32 b = beside(p.k, q, p.y);
                        if (b == k_none || in[b] != 1) return;
                        in[b] = 2;
                        part.push_back(b);
                    });
                }
                if (part.size() - by.size() <= (edge ? k_wide_at_edge : k_wide)) continue;
                for (const u32 b : part) away[b] = 1;
                for (const u32 b : by) away[b] = 0;
                for (u32 off = 0; off < k_by_ceiling && !by.empty(); ++off, by.swap(next)) {
                    next.clear();
                    for (const u32 c : by) {
                        const Place p = places[c];
                        each_beside(p.k, [&](u32 q, u32) {
                            const u32 b = beside(p.k, q, p.y);
                            if (b == k_none || away[b] == 0) return;
                            away[b] = 0;
                            next.push_back(b);
                        });
                    }
                }
            }
            usize kept = 0;
            for (usize a = 0; a < places.size(); ++a) {
                if (away[a] == 0) places[kept++] = places[a];
            }
            if (kept != places.size()) {
                places.resize(kept);
                index();
            }
        }
    }
    // Those at the tile's edge that go on in the next one: something to stand on a sample out, no more than a step off.
    std::vector<u8> goes_on(places.size(), 0);
    {
        std::vector<u32> of;
        std::vector<TileSolids::Spot> out;
        for (u32 a = 0; a < static_cast<u32>(places.size()); ++a) {
            const u32 k = places[a].k;
            if (!at_edge(k)) continue;
            const DVec3 p = NavTile::sample_point({0, 0}, k % n, k / n);
            const auto ask = [&](double x, double z) {
                of.push_back(a);
                out.push_back({static_cast<float>(p.x + x), static_cast<float>(p.z + z), {}});
            };
            if (k % n == 0) ask(-k_nav_spacing, 0.0);
            if (k % n + 1 == n) ask(k_nav_spacing, 0.0);
            if (k / n == 0) ask(0.0, -k_nav_spacing);
            if (k / n + 1 == n) ask(0.0, k_nav_spacing);
        }
        if (!solids.empty()) solids.tops(out);
        const DVec3 corner{t.cell.x * world::k_cell_size, 0.0, t.cell.z * world::k_cell_size};
        for (const Near& o : near) {
            if (o.i0 != 0 && o.i1 + 1 != n && o.j0 != 0 && o.j1 + 1 != n) continue;
            for (usize q = 0; q < out.size(); ++q) {
                const u32 k = places[of[q]].k;
                if (std::fabs(o.top - places[of[q]].y) > s.step_height || k % n + 1 < o.i0 || k % n > o.i1 + 1 || k / n + 1 < o.j0 || k / n > o.j1 + 1) continue;
                if (over(*o.o, o.back, corner.x + static_cast<double>(out[q].x), corner.z + static_cast<double>(out[q].z), 0.0f)) out[q].tops.push_back(o.top);
            }
        }
        for (usize q = 0; q < out.size(); ++q) {
            const float y = places[of[q]].y;
            for (const float top : out[q].tops) goes_on[of[q]] |= std::fabs(top - y) <= s.step_height ? u8{1} : u8{0};
            const std::optional<double> ground = goes_on[of[q]] == 0 ? terrain.height_at(corner.x + static_cast<double>(out[q].x), corner.z + static_cast<double>(out[q].z)) : std::nullopt;
            if (ground && std::fabs(*ground - static_cast<double>(y)) <= static_cast<double>(s.step_height)) goes_on[of[q]] = 1;
        }
    }
    // Those one may get to from the tile's own ground, or from the next tile, or by a link (a crate's top, a roof: none).
    std::vector<u32> todo;
    for (u32 a = 0; a < static_cast<u32>(places.size()); ++a) {
        Place& p = places[a];
        bool from = goes_on[a] != 0 || flights.out(p.k, p.y) || ends_at(ends, p.k, p.y);
        each_beside(p.k, [&](u32 q, u32) { from = from || (t.walkable[q] != 0 && (std::fabs(t.height[q] - p.y) <= s.step_height || flights.climbed(p.k, q, p.y, t.height[q]))); });
        if (!from) continue;
        p.reached = true;
        todo.push_back(a);
    }
    if (todo.empty()) return;
    while (!todo.empty()) {
        const u32 a = todo.back();
        todo.pop_back();
        each_beside(places[a].k, [&](u32 q, u32) {
            const u32 b = beside(places[a].k, q, places[a].y);
            if (b == k_none || places[b].reached) return;
            places[b].reached = true;
            todo.push_back(b);
        });
    }
    // Put on floors part by part, each what hangs together with one surface a sample, on the first with room.
    std::vector<std::vector<u32>> floors; // per floor, per sample: the place (k_none)
    std::vector<u32> part, stamp(usize{n} * n, 0);
    u32 parts = 0;
    for (u32 a = 0; a < static_cast<u32>(places.size()); ++a) {
        if (!places[a].reached || places[a].floor != 0) continue;
        ++parts;
        part.assign(1, a);
        stamp[places[a].k] = parts;
        for (usize at = 0; at < part.size(); ++at) {
            const Place p = places[part[at]];
            each_beside(p.k, [&](u32 q, u32) {
                const u32 b = beside(p.k, q, p.y);
                if (b == k_none || !places[b].reached || places[b].floor != 0 || stamp[q] == parts) return;
                stamp[q] = parts;
                part.push_back(b);
            });
        }
        u32 f = 0;
        const auto room = [&](u32 on) { return std::all_of(part.begin(), part.end(), [&](u32 b) { return floors[on][places[b].k] == k_none; }); };
        while (f < floors.size() && !room(f)) ++f;
        if (f == floors.size()) {
            if (floors.size() >= k_max_floors) {
                for (const u32 b : part) places[b].floor = k_none; // (more than are kept: not walked)
                continue;
            }
            floors.emplace_back(usize{n} * n, k_none);
        }
        for (const u32 b : part) {
            floors[f][places[b].k] = b;
            places[b].floor = f + 1;
        }
    }
    // What stands in the way on each, and the doorways between its rooms.
    const std::vector<u8> dry(usize{n} * n, 0);
    std::vector<std::vector<u8>> all_blocked;
    for (const std::vector<u32>& on : floors) {
        NavTile& floor = t.floors.emplace_back();
        floor.cell = t.cell;
        floor.version = t.version;
        floor.height.assign(usize{n} * n, k_nan);
        floor.walkable.assign(usize{n} * n, 0);
        for (u32 k = 0; k < n * n; ++k) {
            if (on[k] == k_none) continue;
            floor.height[k] = places[on[k]].y;
            floor.walkable[k] = 1;
        }
        std::vector<u8>& blocked = all_blocked.emplace_back(usize{n} * n, u8{0});
        block_by_boxes(near, t.cell, s, floor.walkable, floor.height, blocked, flights.places());
        solids.block(floor.walkable, floor.height, blocked);
        for (u32 k = 0; k < n * n; ++k) {
            if (floor.walkable[k] != 0 && ((!solids.empty() && solids.within(k, floor.height[k]) == TileSolids::Within::sure) || lid(k, floor.height[k]))) blocked[k] = 2;
        }
    }
    for (usize f = 0; f < t.floors.size(); ++f) {
        NavTile& floor = t.floors[f];
        std::vector<u8>& blocked = all_blocked[f];
        pass_beside(floor, near, solids, s, dry, blocked, flights, [&](u32 k, float y, float off) {
            if (t.walkable[k] != 0 && t.walkable[k] != 2 && std::fabs(t.height[k] - y) <= off) return t.height[k];
            for (usize g = 0; g < t.floors.size(); ++g) {
                if (g != f && t.floors[g].walkable[k] != 0 && all_blocked[g][k] == 0 && std::fabs(t.floors[g].height[k] - y) <= off) return t.floors[g].height[k];
            }
            return k_nan;
        });
        for (u32 k = 0; k < n * n; ++k) {
            if (blocked[k] != 0) floor.walkable[k] = 0;
        }
    }
}

// The sides one does not step over (Sample::shut) where the ground jumps by more than a stair's step beside a flight of
// stairs: at its open side a step is as high as where it is taken, and from the middle of one sample to the next says
// little of the way beside (up from the ground the third tread may be within a step there, and the fifth is not).
// (`raised`: the samples of the tile's own floor stood on something, not the ground. Of two on the ground neither is a tread.)
void shut_sides(NavTile& t, const std::vector<u8>& raised, const world::Terrain& terrain, const std::vector<Near>& near, const TileSolids& solids, const NavSettings& s, const Flights& flights) {
    constexpr u32 n = k_nav_side;
    constexpr int k_parts = 5; // a tenth of a metre at a time
    if (near.empty() && solids.empty()) return;
    const auto tile_of = [&](usize f) -> NavTile& { return f == 0 ? t : t.floors[f - 1]; };
    const usize floors = t.floors.size() + 1;
    struct Side {
        u32 k = 0, q = 0, way = 0;
        usize f = 0, g = 0; // the floors of the two (g none, `floors`: over the tile's edge, where the next one's is not known)
        u32 of = 0; // the side this is looked at for (a leg: whether its flight is climbed that way, and by low steps)
        bool sheer = false; // more than a step to the ground there, whatever is between
    };
    std::vector<Side> sides;
    const auto next = [&](usize f, u32 k, u32 q) { // the floor one steps to there (none: `floors`)
        for (usize g = 0; g < floors; ++g) {
            const NavTile& there = tile_of(g);
            if (there.walkable[q] != 0 && (std::fabs(there.height[q] - tile_of(f).height[k]) <= s.step_height || flights.climbed(k, q, tile_of(f).height[k], there.height[q]))) return g;
        }
        return floors;
    };
    const auto each_beside = [](u32 k, const auto& fn) { // (+x, -x, +z, -z)
        if (k % n + 1 < n) fn(k + 1, 0u);
        if (k % n > 0) fn(k - 1, 1u);
        if (k / n + 1 < n) fn(k + n, 2u);
        if (k / n > 0) fn(k - n, 3u);
    };
    // Whether one climbs from sample k to those beside it but `but`.
    const auto climbs = [&](usize f, u32 k, u32 but) {
        bool out = false;
        each_beside(k, [&](u32 q, u32) {
            if (q == but || out) return;
            const usize g = next(f, k, q);
            if (f == 0 && g == 0 && raised[k] == 0 && raised[q] == 0) return; // (the bare ground's slope)
            const float up = g != floors ? std::fabs(tile_of(g).height[q] - tile_of(f).height[k]) : 0.0f;
            out = up > 0.1f;
        });
        return out;
    };
    // (Looked at step by step as the side is: one high step, a doorstep or a flight of such, or two low ones.)
    std::vector<Side> legs;
    const auto look = [&](usize f, u32 k, u32 but, u32 of) {
        each_beside(k, [&](u32 q, u32 way) {
            const usize g = q == but ? floors : next(f, k, q);
            if (g != floors && std::fabs(tile_of(g).height[q] - tile_of(f).height[k]) > 0.1f) legs.push_back({k, q, way, f, g, of, false});
        });
    };
    for (usize f = 0; f < floors; ++f) {
        const NavTile& here = tile_of(f);
        for (u32 k = 0; k < n * n; ++k) {
            if (here.walkable[k] == 0 || here.walkable[k] == 2) continue;
            const u32 edges = (k % n + 1 == n ? 1u : 0u) | (k % n == 0 ? 2u : 0u) | (k / n + 1 == n ? 4u : 0u) | (k / n == 0 ? 8u : 0u);
            const auto side = [&](u32 q, u32 way, usize g, bool sheer, bool up) {
                if (!up) return;
                const u32 of = static_cast<u32>(sides.size());
                sides.push_back({k, q, way, f, g, of, sheer});
                look(f, k, q, of);
                if (g != floors) look(g, q, k, of);
            };
            for (u32 way = 0; way < 4 && edges != 0; ++way) {
                if ((edges >> way & 1u) != 0 && !(f == 0 && raised[k] == 0)) side(k, way, floors, false, climbs(f, k, k));
            }
            // (Too high to step off at all: no way goes over that side, nor cornerwise past it, or one brushes the tread's
            // edge on the way by and is up on the stairs again.)
            for (u32 way = 0; way < 4; ++way) {
                if ((edges >> way & 1u) != 0 || (f == 0 && raised[k] == 0)) continue;
                const u32 q = way == 0 ? k + 1 : way == 1 ? k - 1 : way == 2 ? k + n : k - n;
                if (t.walkable[q] == 0 || t.walkable[q] == 2 || next(f, k, q) != floors) continue;
                side(q, way, floors, true, climbs(f, k, q));
            }
            for (u32 way = 0; way < 4; way += 2) {
                if (way == 0 ? k % n + 1 == n : k / n + 1 == n) continue;
                const u32 q = way == 0 ? k + 1 : k + n;
                const usize g = next(f, k, q);
                if (g == floors || tile_of(g).walkable[q] == 2 || !(std::fabs(tile_of(g).height[q] - here.height[k]) > k_side_step)) continue;
                if (f == 0 && g == 0 && raised[k] == 0 && raised[q] == 0) continue;
                side(q, way, g, false, climbs(f, k, q) || climbs(g, q, k));
            }
        }
    }
    if (sides.empty()) return;
    const usize own = sides.size();
    sides.insert(sides.end(), legs.begin(), legs.end());
    // The ground between the two, and where it jumps.
    std::vector<TileSolids::Spot> spots;
    for (const Side& side : sides) {
        for (int p = 1; p <= k_parts; ++p) {
            const DVec3 a = NavTile::sample_point({0, 0}, side.k % n, side.k / n);
            const double on = k_nav_spacing * p / k_parts * (side.way % 2 == 0 ? 1.0 : -1.0);
            spots.push_back({static_cast<float>(a.x + (side.way < 2 ? on : 0.0)), static_cast<float>(a.z + (side.way < 2 ? 0.0 : on)), {}});
        }
    }
    solids.tops(spots);
    const DVec3 corner{t.cell.x * world::k_cell_size, 0.0, t.cell.z * world::k_cell_size};
    std::vector<std::pair<u32, u32>> by; // (sample, side)
    for (u32 at = 0; at < static_cast<u32>(sides.size()); ++at) by.push_back({sides[at].k, at});
    std::sort(by.begin(), by.end());
    for (const Near& o : near) {
        // (A side's spots reach a sample past its own.)
        const u32 i0 = o.i0 > 0 ? o.i0 - 1 : 0, i1 = std::min(o.i1 + 1, n - 1);
        for (u32 j = o.j0 > 0 ? o.j0 - 1 : 0; j <= std::min(o.j1 + 1, n - 1); ++j) {
            for (auto at = std::lower_bound(by.begin(), by.end(), std::pair<u32, u32>{j * n + i0, 0u}); at != by.end() && at->first <= j * n + i1; ++at) {
                for (usize p = usize{at->second} * k_parts; p < (usize{at->second} + 1) * k_parts; ++p) {
                    if (over(*o.o, o.back, corner.x + static_cast<double>(spots[p].x), corner.z + static_cast<double>(spots[p].z), 0.0f)) spots[p].tops.push_back(o.top);
                }
            }
        }
    }
    // (The ground as well: a hillside beside a house goes up as steep, and is walked.)
    std::vector<u32> treads; // how many of a spot's tops are no ground
    treads.reserve(spots.size());
    for (TileSolids::Spot& spot : spots) {
        treads.push_back(static_cast<u32>(spot.tops.size()));
        const std::optional<double> ground = terrain.height_at(corner.x + static_cast<double>(spot.x), corner.z + static_cast<double>(spot.z));
        if (ground && std::isfinite(*ground)) spot.tops.push_back(static_cast<float>(*ground));
    }
    // The most it goes up or down at once on the way there (no more than it ends off, past an edge), and from where to where.
    struct Jump {
        float most = 0.0f, low = 0.0f, high = 0.0f;
    };
    const auto jumps = [&](usize at) {
        const Side& side = sides[at];
        const bool past = side.g == floors;
        const float start = tile_of(side.f).height[side.k], to = past ? start : tile_of(side.g).height[side.q];
        const float lo = std::min(start, to) - (past ? s.step_height : 0.0f), hi = std::max(start, to) + (past ? s.step_height : 0.0f);
        float before = start;
        Jump jump;
        for (int p = 1; p <= k_parts; ++p) {
            float here = p == k_parts && !past ? to : -std::numeric_limits<float>::infinity();
            if (p < k_parts || past) {
                for (const float y : spots[at * static_cast<usize>(k_parts) + static_cast<usize>(p) - 1].tops) {
                    if (y <= hi + k_side_step && y >= lo - k_side_step) here = std::max(here, y);
                }
                if (!std::isfinite(here)) continue; // (a gap: as before it)
            }
            if (std::fabs(here - before) > jump.most) jump = {std::fabs(here - before), std::min(here, before), std::max(here, before)};
            before = here;
        }
        if (past) jump.most = std::min(jump.most, std::fabs(before - start));
        return jump;
    };
    // The sides beside a flight of stairs, and the legs of each.
    std::vector<u8> stairs(own, 0);
    std::vector<std::pair<u32, u32>> of; // (side, leg)
    for (usize at = own; at < sides.size(); ++at) {
        of.push_back({sides[at].of, static_cast<u32>(at)});
        if (stairs[sides[at].of] == 0 && jumps(at).most <= k_high_step) stairs[sides[at].of] = 1;
    }
    std::sort(of.begin(), of.end());
    // Up by more than a low step: one high one, or two low ones at once, over the open side. Then the tread between
    // the two lies beside it.
    const auto two = [&](usize at, const Jump& jump) {
        for (auto leg = std::lower_bound(of.begin(), of.end(), std::pair<u32, u32>{static_cast<u32>(at), 0u}); leg != of.end() && leg->first == at; ++leg) {
            for (usize p = leg->second * static_cast<usize>(k_parts); p < (leg->second + usize{1}) * static_cast<usize>(k_parts); ++p) {
                for (u32 k = 0; k < treads[p]; ++k) {
                    if (spots[p].tops[k] > jump.low + 0.08f && spots[p].tops[k] < jump.high - 0.08f) return true;
                }
            }
        }
        return false;
    };
    for (usize at = 0; at < own; ++at) {
        const Side& side = sides[at];
        if (stairs[at] == 0) continue;
        if (!side.sheer) {
            const Jump jump = jumps(at);
            if (!(jump.most > k_side_step) || (jump.most <= k_high_step && !two(at, jump))) continue;
        }
        tile_of(side.f).walkable[side.k] |= static_cast<u8>(1u << (2 + side.way));
        if (side.g != floors) tile_of(side.g).walkable[side.q] |= static_cast<u8>(1u << (3 + side.way));
    }
}

// The samples a steep flight goes on from (k_flight), and the sides where it does not: between two of them where no tread
// leads up, and from one of them where something stands across (a low rail, which does not stand in the way beside it there).
void mark_flights(NavTile& t, const Flights& flights, const std::vector<Near>& boxes, const TileSolids& solids, const NavSettings& s) {
    constexpr u32 n = k_nav_side;
    if (flights.empty()) return;
    const auto tile_of = [&](usize f) -> NavTile& { return f == 0 ? t : t.floors[f - 1]; };
    const auto on = [](const NavTile& of, u32 k) { return (of.walkable[k] & k_flight) != 0; };
    u32 last = ~0u;
    for (const auto& [k, y] : flights.places()) {
        for (usize f = 0; f <= t.floors.size(); ++f) {
            NavTile& here = tile_of(f);
            if ((here.walkable[k] & 1) == 0 || !(std::fabs(here.height[k] - y) < 0.02f)) continue;
            here.walkable[k] |= static_cast<u8>(k_flight | flights.shut_out(k, y) << 2);
        }
    }
    for (const auto& [k, y] : flights.places()) {
        if (k == last) continue;
        last = k;
        for (usize f = 0; f <= t.floors.size(); ++f) {
            NavTile& here = tile_of(f);
            if (!on(here, k)) continue;
            for (u32 way = 0; way < 4; way += 2) {
                if (way == 0 ? k % n + 1 == n : k / n + 1 == n) continue;
                const u32 q = way == 0 ? k + 1 : k + n;
                bool shut = false;
                for (usize g = 0; g <= t.floors.size(); ++g) {
                    NavTile& there = tile_of(g);
                    if (!on(there, q)) continue;
                    const float off = std::fabs(there.height[q] - here.height[k]);
                    if (!(off > flights.step()) || off > k_flight_steps * flights.step() || flights.climbed(k, q, here.height[k], there.height[q])) continue;
                    there.walkable[q] |= static_cast<u8>(8u << way);
                    shut = true;
                }
                if (shut) here.walkable[k] |= static_cast<u8>(4u << way);
            }
        }
    }
    // (From each so marked, its other sides too; and back from the one beside.)
    std::vector<TileSolids::Crossing> ways;
    last = ~0u;
    const auto each_side = [&](const auto& fn) { // (sample, its floor, way, sample there, its floor: none past the edge or where there is nothing)
        for (const auto& [k, y] : flights.places()) {
            if (k == last) continue;
            last = k;
            for (usize f = 0; f <= t.floors.size(); ++f) {
                const NavTile& here = tile_of(f);
                if (!on(here, k)) continue;
                for (u32 way = 0; way < 4; ++way) {
                    const bool edge = way == 0 ? k % n + 1 == n : way == 1 ? k % n == 0 : way == 2 ? k / n + 1 == n : k / n == 0;
                    if (edge) {
                        fn(k, f, way, k, t.floors.size() + 1, flights.out_to(k, way, here.height[k]));
                        continue;
                    }
                    const u32 q = way == 0 ? k + 1 : way == 1 ? k - 1 : way == 2 ? k + n : k - n;
                    for (usize g = 0; g <= t.floors.size(); ++g) {
                        const NavTile& there = tile_of(g);
                        if ((there.walkable[q] & 1) == 0 || !(std::fabs(there.height[q] - here.height[k]) <= k_flight_steps * s.step_height)) continue;
                        if (!on(there, q) && !(std::fabs(there.height[q] - here.height[k]) <= s.step_height)) continue;
                        fn(k, f, way, q, g, there.height[q]);
                    }
                }
            }
        }
    };
    each_side([&](u32 k, usize f, u32 way, u32, usize, float to) {
        ways.push_back({k, way, tile_of(f).height[k], to, false});
    });
    solids.find_crossed(ways);
    for (const Near& o : boxes) {
        for (u32 j = o.j0; j <= o.j1; ++j) {
            auto at = std::lower_bound(ways.begin(), ways.end(), j * n + o.i0, [](const TileSolids::Crossing& w, u32 k) { return w.k < k; });
            for (; at != ways.end() && at->k <= j * n + o.i1; ++at) {
                constexpr int k_parts = TileSolids::Crossing::k_parts;
                if (at->crossed || !(o.top > std::min(at->from, at->to) + s.step_height) || !(o.bottom < std::max(at->from, at->to) + s.clearance)) continue;
                const DVec3 p = NavTile::sample_point(t.cell, at->k % n, at->k / n);
                const double part = k_nav_spacing / k_parts * (at->way % 2 == 0 ? 1.0 : -1.0);
                for (int q = 0; q <= k_parts && !at->crossed; ++q) at->crossed = o.top > at->at(q) + s.step_height && o.bottom < at->at(q) + s.clearance && over(*o.o, o.back, p.x + (at->way < 2 ? part * q : 0.0), p.z + (at->way < 2 ? 0.0 : part * q), 0.005f);
            }
        }
    }
    usize at = 0;
    last = ~0u;
    each_side([&](u32 k, usize f, u32 way, u32 q, usize g, float) {
        if (!ways[at++].crossed) return;
        tile_of(f).walkable[k] |= static_cast<u8>(4u << way);
        if (g <= t.floors.size()) tile_of(g).walkable[q] |= static_cast<u8>(4u << (way ^ 1u));
    });
}

// The floors' ground kept where one gets there from the tile's own, or may from the next tile or by a link (k_unsure).
void keep_reached(NavTile& t, const NavSettings& s, const LinkEnds& ends) {
    constexpr u32 n = k_nav_side;
    if (t.floors.empty()) return;
    const auto each_beside = [](u32 k, const auto& fn) { // (+x, -x, +z, -z)
        if (k % n + 1 < n) fn(k + 1, 0u);
        if (k % n > 0) fn(k - 1, 1u);
        if (k / n + 1 < n) fn(k + n, 2u);
        if (k / n > 0) fn(k - n, 3u);
    };
    std::vector<std::vector<u8>> reached(t.floors.size() + 1, std::vector<u8>(usize{n} * n, 0));
    const auto tile_of = [&](u32 f) -> NavTile& { return f == 0 ? t : t.floors[f - 1]; };
    std::vector<std::pair<u32, u32>> from; // (floor, sample)
    const auto spread = [&](u8 mark) {
        while (!from.empty()) {
            const auto [f, k] = from.back();
            from.pop_back();
            const NavTile& here = tile_of(f);
            const auto shut = [](const NavTile& of, u32 q, u32 way) { return (u32{of.walkable[q]} >> (2 + way) & 1u) != 0; };
            each_beside(k, [&](u32 q, u32 way) {
                for (u32 g = 0; g <= t.floors.size(); ++g) {
                    const NavTile& there = tile_of(g);
                    if (there.walkable[q] == 0 || !(std::fabs(there.height[q] - here.height[k]) <= NavMap::step_between(NavMap::Sample::of(here.walkable[k], 0.0f), NavMap::Sample::of(there.walkable[q], 0.0f), s.step_height))) continue;
                    if (reached[g][q] != 0 || shut(here, k, way) || shut(there, q, way ^ 1u)) continue;
                    reached[g][q] = mark;
                    from.push_back({g, q});
                }
            });
        }
    };
    for (u32 k = 0; k < n * n; ++k) {
        if (t.walkable[k] == 0 || (t.walkable[k] & k_unsure) != 0) continue;
        reached[0][k] = 1;
        from.push_back({0, k});
    }
    spread(1);
    for (u32 f = 0; f <= t.floors.size(); ++f) {
        const NavTile& floor = tile_of(f);
        for (u32 k = 0; k < n * n; ++k) {
            if (floor.walkable[k] == 0 || reached[f][k] != 0 || !(f == 0 || at_edge(k) || ends_at(ends, k, floor.height[k]))) continue;
            reached[f][k] = 2;
            from.push_back({f, k});
        }
    }
    spread(2);
    for (u32 k = 0; k < n * n; ++k) {
        if (reached[0][k] == 1) t.walkable[k] &= static_cast<u8>(~k_unsure); // (got to over a floor)
    }
    for (u32 f = 1; f <= t.floors.size(); ++f) {
        NavTile& floor = tile_of(f);
        for (u32 k = 0; k < n * n; ++k) {
            if (reached[f][k] == 0) floor.walkable[k] = 0;
            if (reached[f][k] == 2) floor.walkable[k] |= k_unsure;
            floor.walkable_count += floor.walkable[k] != 0 ? 1u : 0u;
        }
        std::erase_if(floor.asides, [&](const NavTile::Aside& a) { return floor.walkable[a.sample] == 0; });
    }
    std::erase_if(t.floors, [](const NavTile& floor) { return floor.walkable_count == 0; });
    for (NavTile& floor : t.floors) build_coarse(floor, s.step_height);
}

} // namespace

DVec3 NavTile::sample_point(world::CellCoord cell, u32 i, u32 j) {
    return {cell.x * world::k_cell_size + (i + 0.5) * k_nav_spacing, 0.0,
            cell.z * world::k_cell_size + (j + 0.5) * k_nav_spacing};
}

NavTile build_tile(world::CellCoord cell, const world::Terrain& terrain, std::span<const Obstacle> obstacles,
                   const NavSettings& settings, std::span<const world::Water> waters, std::span<const DVec3> link_ends) {
    const NavSettings s = cleaned(settings);
    LinkEnds ends;
    for (const DVec3& e : link_ends) {
        const i64 i = NavMap::sample_of(e.x) - i64{cell.x} * k_nav_side, j = NavMap::sample_of(e.z) - i64{cell.z} * k_nav_side;
        if (i >= 0 && i < k_nav_side && j >= 0 && j < k_nav_side && std::isfinite(e.y)) ends.push_back({static_cast<u32>(j * k_nav_side + i), static_cast<float>(e.y)});
    }
    std::sort(ends.begin(), ends.end());
    constexpr u32 n = k_nav_side;
    NavTile t;
    t.cell = cell;
    t.version = new_version();
    t.height.assign(usize{n} * n, k_nan);
    t.walkable.assign(usize{n} * n, 0);
    std::vector<u8> raised(usize{n} * n, 0);
    // The ground (one sample past each side, for the slopes at the edges),
    // and how steep it is.
    const double h = k_nav_spacing;
    const float max_gradient = std::tan(degrees_to_radians(s.max_slope_degrees));
    constexpr u32 m = n + 2;
    std::vector<double> ground(usize{m} * m, std::numeric_limits<double>::quiet_NaN());
    for (u32 j = 0; j < m; ++j) {
        for (u32 i = 0; i < m; ++i) {
            const DVec3 p = NavTile::sample_point(cell, i, j) - DVec3{h, 0.0, h};
            const std::optional<double> at = terrain.height_at(p.x, p.z);
            if (at && std::isfinite(*at)) ground[usize{j} * m + i] = *at;
        }
    }
    // Whether the ground itself is in one's way or over one's head who stands on something at `height` there: at the
    // mouth of a cave it ends in the air over the way in, lower the farther out.
    const auto lid = [&](u32 k, float height) {
        const double low = static_cast<double>(height) + static_cast<double>(s.step_height), high = static_cast<double>(height) + static_cast<double>(s.clearance);
        double least = std::numeric_limits<double>::infinity(), most = -least;
        for (u32 j = k / n; j <= k / n + 2; ++j) {
            for (u32 i = k % n; i <= k % n + 2; ++i) {
                const double g = ground[usize{j} * m + i];
                if (!std::isfinite(g)) continue;
                least = std::min(least, g);
                most = std::max(most, g);
            }
        }
        if (!(most > low) || !(least < high)) return false;
        const DVec3 p = NavTile::sample_point(cell, k % n, k / n);
        const double r = static_cast<double>(s.agent_radius), slant = r * 0.7071;
        const double x[9] = {0.0, r, -r, 0.0, 0.0, slant, slant, -slant, -slant}, z[9] = {0.0, 0.0, 0.0, r, -r, slant, -slant, slant, -slant};
        for (int q = 0; q < 9; ++q) {
            const std::optional<double> g = terrain.height_at(p.x + x[q], p.z + z[q]);
            if (g && *g > low && *g < high) return true;
        }
        return false;
    };
    // The water's surface over each sample (the highest; none: far below): each body looked at
    // only over the samples its ground's box covers.
    std::vector<float> surface(usize{n} * n, -std::numeric_limits<float>::infinity());
    std::vector<u8> deep(usize{n} * n, 0);
    {
        const double wx0 = cell.x * world::k_cell_size, wz0 = cell.z * world::k_cell_size;
        for (const world::Water& w : waters) {
            if (!w.visible) continue;
            u32 i0 = 0, i1 = n - 1, j0 = 0, j1 = n - 1;
            double bx0 = 0.0, bz0 = 0.0, bx1 = 0.0, bz1 = 0.0;
            if (world::water_bounds(w, bx0, bz0, bx1, bz1)) {
                const double lo_i = std::floor((bx0 - wx0) / h), hi_i = std::floor((bx1 - wx0) / h);
                const double lo_j = std::floor((bz0 - wz0) / h), hi_j = std::floor((bz1 - wz0) / h);
                if (!(hi_i >= 0) || !(hi_j >= 0) || !(lo_i < n) || !(lo_j < n)) continue; // (not here, or not numbers)
                i0 = static_cast<u32>(std::max(lo_i, 0.0)), i1 = static_cast<u32>(std::min(hi_i, n - 1.0));
                j0 = static_cast<u32>(std::max(lo_j, 0.0)), j1 = static_cast<u32>(std::min(hi_j, n - 1.0));
            } else if (w.kind != world::WaterKind::sea) {
                continue; // (no shore, no path: nowhere)
            }
            const std::span<const world::Water> one(&w, 1);
            for (u32 j = j0; j <= j1; ++j) {
                for (u32 i = i0; i <= i1; ++i) {
                    const DVec3 p = NavTile::sample_point(cell, i, j);
                    const std::optional<world::WaterHere> at = world::water_at(one, p.x, p.z);
                    if (at && std::isfinite(at->level)) surface[usize{j} * n + i] = std::max(surface[usize{j} * n + i], at->level);
                }
            }
        }
    }
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const usize c = usize{j + 1} * m + (i + 1);
            const double here = ground[c];
            if (!std::isfinite(here)) continue;
            const usize k = usize{j} * n + i;
            t.height[k] = static_cast<float>(here);
            const auto or_here = [&](usize at) { return std::isfinite(ground[at]) ? ground[at] : here; };
            const double dx = (or_here(c + 1) - or_here(c - 1)) / (2.0 * h);
            const double dz = (or_here(c + m) - or_here(c - m)) / (2.0 * h);
            t.walkable[k] = std::sqrt(dx * dx + dz * dz) <= max_gradient ? 1 : 0;
            // Deep water over it: swum, whatever the bed's slope. (Until the end one stands
            // wade_depth under the surface there: what floats or stands in the water is in a
            // swimmer's way, or stood on, by where the swimmer is, not by the bed far below.)
            if (surface[k] - static_cast<float>(here) >= s.wade_depth) {
                t.height[k] = surface[k] - s.wade_depth;
                t.walkable[k] = 1;
                deep[k] = 1;
            }
        }
    }
    // The obstacles reaching this tile, with the samples their grown footprints cover.
    const double x0 = cell.x * world::k_cell_size, z0 = cell.z * world::k_cell_size;
    std::vector<Near> near;
    TileSolids solids(cell, s);
    for (const Obstacle& o : obstacles) {
        if (!std::isfinite(o.center.x) || !std::isfinite(o.center.y) || !std::isfinite(o.center.z)) continue;
        const Vec3 a = rotate(o.rotation, Vec3{std::fabs(o.half.x), 0.0f, 0.0f});
        const Vec3 b = rotate(o.rotation, Vec3{0.0f, std::fabs(o.half.y), 0.0f});
        const Vec3 c = rotate(o.rotation, Vec3{0.0f, 0.0f, std::fabs(o.half.z)});
        const double rx = std::fabs(a.x) + std::fabs(b.x) + std::fabs(c.x) + s.agent_radius;
        const double rz = std::fabs(a.z) + std::fabs(b.z) + std::fabs(c.z) + s.agent_radius;
        if (!std::isfinite(rx) || !std::isfinite(rz)) continue;
        const double lo_i = std::floor((o.center.x - rx - x0) / h), hi_i = std::floor((o.center.x + rx - x0) / h);
        const double lo_j = std::floor((o.center.z - rz - z0) / h), hi_j = std::floor((o.center.z + rz - z0) / h);
        if (hi_i < 0 || hi_j < 0 || lo_i >= n || lo_j >= n) continue;
        const float reach = vertical_reach(o);
        if (o.solid != nullptr) {
            solids.add(o, static_cast<float>(o.center.y) - reach - 0.1f, static_cast<float>(o.center.y) + reach + 0.1f);
            continue;
        }
        near.push_back({&o, conjugate(normalize(o.rotation)), static_cast<float>(o.center.y) + reach,
                        static_cast<float>(o.center.y) - reach, static_cast<u32>(std::max(lo_i, 0.0)),
                        static_cast<u32>(std::min(hi_i, n - 1.0)), static_cast<u32>(std::max(lo_j, 0.0)),
                        static_cast<u32>(std::min(hi_j, n - 1.0))});
    }
    // Lowest top first: a stack of low things is stepped up one by one,
    // whatever order they come in.
    std::stable_sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.top < b.top; });
    // Where there is no ground, the ground is the lowest top over a sample
    // with no lid too low over it (a floor, a deck with no terrain under it;
    // not a footing under the floor). What stands on it (its bottom within a
    // step of the top: a wall) is in the way there, below.
    solids.sort();
    struct Top {
        usize k;
        float top, bottom;
        u8 stood = 0; // 0: a box, or a solid's face that looks up; 1: one that looks down (only where there is no other); 2: too steep
    };
    std::vector<Top> tops;
    for (const Near& o : near) {
        for (u32 j = o.j0; j <= o.j1; ++j) {
            for (u32 i = o.i0; i <= o.i1; ++i) {
                const usize k = usize{j} * n + i;
                if (std::isfinite(t.height[k])) continue; // ground (perhaps too steep: not a floor)
                const DVec3 p = NavTile::sample_point(cell, i, j);
                if (over(*o.o, o.back, p.x, p.z, 0.0f)) tops.push_back({k, o.top, o.bottom, 0});
            }
        }
    }
    if (!solids.empty()) {
        for (u32 k = 0; k < n * n; ++k) {
            if (std::isfinite(t.height[k])) continue;
            for (const TileSolids::Hit& hit : solids.over(k)) {
                tops.push_back({k, hit.y, hit.y, static_cast<u8>(!hit.flat ? 2 : hit.up ? 0 : 1)});
            }
        }
    }
    std::sort(tops.begin(), tops.end(), [](const Top& a, const Top& b) { return a.k != b.k ? a.k < b.k : a.top < b.top; });
    for (usize a = 0; a < tops.size();) {
        usize b = a;
        while (b < tops.size() && tops[b].k == tops[a].k) ++b;
        for (usize look = 0; look < 2 * (b - a); ++look) { // (every face that looks up before one that looks down)
            const usize c = a + look % (b - a);
            if (tops[c].stood != look / (b - a)) continue;
            const float g = tops[c].top;
            bool room = solids.within(static_cast<u32>(tops[c].k), g) != TileSolids::Within::sure;
            for (usize d = a; d < b && room; ++d) {
                room = d == c || !(tops[d].bottom > g + s.step_height && tops[d].bottom < g + s.clearance);
            }
            if (room) {
                t.height[tops[c].k] = g;
                t.walkable[tops[c].k] = 1;
                raised[tops[c].k] = 1;
                break;
            }
        }
        a = b;
    }
    Flights flights;
    flights.build(t, terrain, near, solids, s);
    solids.set_flights(flights.places());
    // ...then low things are stood on (their top within a step of where one stands; the solids'
    // after the boxes, then once more each: a step of the one on the other)...
    const std::vector<float> first = solids.empty() ? std::vector<float>{} : t.height;
    const auto stand = [&](u32 k, float top) {
        if (top > t.height[k]) {
            t.height[k] = top;
            raised[k] = 1;
        }
        if (raised[k] != 0) t.walkable[k] = 1; // a floor over steep ground is flat
    };
    for (int round = 0; round < (solids.empty() ? 1 : 2); ++round) {
        for (const Near& o : near) {
            for (u32 j = o.j0; j <= o.j1; ++j) {
                for (u32 i = o.i0; i <= o.i1; ++i) {
                    const u32 k = j * n + i;
                    const float g = t.height[k];
                    if (!(o.top > g - s.clearance) || o.top > g + s.step_height) continue; // NaN ground: never stood on
                    const DVec3 p = NavTile::sample_point(cell, i, j);
                    if (over(*o.o, o.back, p.x, p.z, 0.0f)) stand(k, o.top);
                }
            }
        }
        for (u32 k = 0; k < n * n && !solids.empty(); ++k) {
            for (const TileSolids::Hit& hit : solids.over(k)) {
                if (hit.up && hit.flat && hit.y > t.height[k] - 0.01f && hit.y <= t.height[k] + s.step_height) stand(k, hit.y);
            }
        }
    }
    // ...then what stands in the way, from a step above where one stands up to head room.
    std::vector<u8> blocked(usize{n} * n, 0); // 1: something too near; 2: within a solid
    if (!near.empty() || !solids.empty()) {
        block_by_boxes(near, cell, s, t.walkable, t.height, blocked, flights.places());
        solids.block(t.walkable, t.height, blocked);
        std::vector<u8> perhaps, high; // within a solid with no underside, or under an awning; stood on higher up
        std::vector<float> low;        // where one would have stood then
        if (!solids.empty()) {
            perhaps.assign(usize{n} * n, 0);
            const auto look = [&](u32 k) {
                const TileSolids::Within in = solids.within(k, t.height[k]);
                if (in == TileSolids::Within::sure) blocked[k] = 2;
                perhaps[k] = in == TileSolids::Within::perhaps ? 1 : 0;
            };
            for (u32 k = 0; k < n * n; ++k) {
                if (t.walkable[k] != 0) look(k);
            }
            // Where one cannot stand on the ground, perhaps on what is built over it: up a flight of
            // stairs, a floor on its footing. (The lowest there is room on; kept below if one gets there.)
            high.assign(usize{n} * n, 0);
            low = t.height;
            // (What was stepped up in one place, tread on tread, by more than one step: a wall of planks is not climbed.)
            for (u32 k = 0; k < n * n; ++k) {
                if (t.walkable[k] == 0 || !(t.height[k] > first[k] + s.step_height)) continue;
                high[k] = 1;
                low[k] = first[k];
            }
            std::vector<u8> ask(usize{n} * n, 0), too_near;
            std::vector<float> at = t.height;
            for (int level = 0; level < 4; ++level) {
                bool any = false;
                for (u32 k = 0; k < n * n; ++k) {
                    ask[k] = 0;
                    if ((t.walkable[k] != 0 && blocked[k] == 0) || (high[k] != 0 && blocked[k] == 0) || !std::isfinite(at[k])) continue;
                    for (const TileSolids::Hit& hit : solids.over(k)) {
                        if (!hit.up || !hit.flat || !(hit.y > at[k] + s.step_height) || solids.within(k, hit.y) == TileSolids::Within::sure) continue;
                        // (A roof far over ground that something else stands too near is not what it is built on.)
                        if (blocked[k] != 2 && !(hit.y < low[k] + s.clearance)) break;
                        // (Of several a step apart, the highest: a tread on its string.)
                        at[k] = hit.y;
                        for (const TileSolids::Hit& more : solids.over(k)) {
                            if (more.up && more.flat && more.y > at[k] && more.y <= at[k] + s.step_height) at[k] = more.y;
                        }
                        ask[k] = 1;
                        any = true;
                        break;
                    }
                }
                if (!any) break;
                too_near.assign(usize{n} * n, 0);
                block_by_boxes(near, cell, s, ask, at, too_near, flights.places());
                solids.block(ask, at, too_near);
                for (u32 k = 0; k < n * n; ++k) {
                    // (Too near something there as well: the first such kept, a doorway may go through it.)
                    if (ask[k] == 0 || (too_near[k] != 0 && high[k] != 0)) continue;
                    t.height[k] = at[k];
                    t.walkable[k] = 1;
                    high[k] = 1;
                    raised[k] = 1;
                    blocked[k] = 0;
                    look(k);
                    if (too_near[k] != 0) blocked[k] = 1;
                }
            }
        }
        for (u32 k = 0; k < n * n; ++k) {
            if (raised[k] != 0 && blocked[k] == 0 && lid(k, t.height[k])) blocked[k] = 2;
        }
        pass_beside(t, near, solids, s, deep, blocked, flights);
        for (usize k = 0; k < blocked.size(); ++k) {
            if (blocked[k] != 0) t.walkable[k] = 0;
        }
        if (!solids.empty()) {
            // What is higher up is kept where one gets there from the ground (or may from the next tile):
            // not the top of a crate.
            std::vector<u32> from;
            std::vector<u8> reached(usize{n} * n, 0);
            const auto from_edge = [&](const auto& in) { // those that only the next tile may lead to
                std::vector<u8> before = reached;
                for (u32 k = 0; k < n * n; ++k) {
                    if (t.walkable[k] == 0 || reached[k] != 0 || !at_edge(k)) continue;
                    reached[k] = 1;
                    from.push_back(k);
                }
                reach(in, t.walkable, t.height, s.step_height, from, reached, flights);
                for (u32 k = 0; k < n * n; ++k) {
                    if (reached[k] != 0 && before[k] == 0 && t.walkable[k] != 0) t.walkable[k] |= k_unsure;
                }
            };
            for (u32 k = 0; k < n * n; ++k) {
                if (t.walkable[k] == 0 || high[k] != 0) continue;
                reached[k] = 1;
                from.push_back(k);
            }
            // (Through what is walked only: not over a wall's top that something stands on.)
            std::vector<u8> up(usize{n} * n, 0);
            for (u32 k = 0; k < n * n; ++k) up[k] = high[k] != 0 && t.walkable[k] != 0 ? 1 : 0;
            reach(up, t.walkable, t.height, s.step_height, from, reached, flights);
            from_edge(up);
            for (u32 k = 0; k < n * n; ++k) {
                if (high[k] == 0 || (t.walkable[k] != 0 && reached[k] != 0)) continue;
                t.walkable[k] = 0;
                t.height[k] = low[k];
            }
            // Ground under something with no underside that nothing leads out of: a rock's inside.
            for (u32 k = 0; k < n * n; ++k) {
                reached[k] = t.walkable[k] != 0 && perhaps[k] == 0 && (t.walkable[k] & k_unsure) == 0 ? 1 : 0;
                if (reached[k] != 0) from.push_back(k);
            }
            reach(t.walkable, t.walkable, t.height, s.step_height, from, reached, flights);
            from_edge(t.walkable);
            for (u32 k = 0; k < n * n; ++k) {
                if (reached[k] == 0) t.walkable[k] = 0;
            }
        }
        std::erase_if(t.asides, [&](const NavTile::Aside& a) { return t.walkable[a.sample] == 0; });
    }
    // ...and where the water is deep and nothing is stood on over it, it is swum.
    // (Its height the bed's again: the search takes no step between two deep samples, and
    // from the shallows in, the bed's.)
    for (usize k = 0; k < t.walkable.size(); ++k) {
        if (deep[k] == 0 || raised[k] != 0) continue;
        if ((t.walkable[k] & 3) == 1) t.walkable[k] = 2;
        t.height[k] = static_cast<float>(ground[usize{k / n + 1} * m + (k % n + 1)]);
    }
    for (const u8 w : t.walkable) t.walkable_count += w != 0 ? 1u : 0u;
    add_floors(t, terrain, near, solids, s, lid, surface, ends, flights);
    shut_sides(t, raised, terrain, near, solids, s, flights);
    mark_flights(t, flights, near, solids, s);
    keep_reached(t, s, ends);
    build_coarse(t, s.step_height);
    return t;
}

void build_coarse(NavTile& tile, float step_height) {
    const u32 n = k_nav_side;
    tile.region.assign(usize{n} * n, 0);
    tile.coarse.clear();
    tile.coarse_first.fill(0);
    if (tile.walkable.size() != usize{n} * n || tile.height.size() != usize{n} * n) return;
    const float step = (std::isfinite(step_height) ? step_height : 0.0f) + k_even;
    const auto sample = [&](u32 i, u32 j) {
        const usize k = usize{j} * n + i;
        return NavMap::Sample::of(tile.walkable[k], tile.height[k]);
    };
    std::vector<std::pair<u32, u32>> todo;
    struct Sum {
        double x = 0.0, z = 0.0;
        u32 count = 0, deep = 0;
    };
    std::vector<Sum> sums;
    for (u32 b = 0; b < k_coarse_side * k_coarse_side; ++b) {
        tile.coarse_first[b] = static_cast<u16>(tile.coarse.size());
        const u32 i0 = (b % k_coarse_side) * k_coarse_block, j0 = (b / k_coarse_side) * k_coarse_block;
        // (At most 255 regions a block: past that, samples each alone, the rest
        // share the last. More joined than is, never less: the search finds out.)
        sums.clear();
        for (u32 j = j0; j < j0 + k_coarse_block; ++j) {
            for (u32 i = i0; i < i0 + k_coarse_block; ++i) {
                if (tile.walkable[usize{j} * n + i] == 0 || tile.region[usize{j} * n + i] != 0) continue;
                // A region: what is reached from here inside the block.
                if (sums.size() < 255) sums.emplace_back();
                const u8 r = static_cast<u8>(sums.size());
                Sum& sum = sums.back();
                tile.region[usize{j} * n + i] = r;
                todo.assign(1, {i, j});
                while (!todo.empty()) {
                    const auto [ci, cj] = todo.back();
                    todo.pop_back();
                    const NavMap::Sample here = sample(ci, cj);
                    sum.x += ci + 0.5;
                    sum.z += cj + 0.5;
                    ++sum.count;
                    sum.deep += here.deep ? 1u : 0u;
                    for (int d = 0; d < 8; ++d) {
                        const i64 ti = i64{ci} + k_di[d], tj = i64{cj} + k_dj[d];
                        if (ti < i0 || tj < j0 || ti >= i0 + k_coarse_block || tj >= j0 + k_coarse_block) continue;
                        const u32 ui = static_cast<u32>(ti), uj = static_cast<u32>(tj);
                        if (tile.region[usize{uj} * n + ui] != 0) continue;
                        if (!linked(here, sample(ui, uj), sample(ui, cj), sample(ci, uj), d, step)) continue;
                        tile.region[usize{uj} * n + ui] = r;
                        todo.emplace_back(ui, uj);
                    }
                }
            }
        }
        for (const Sum& sum : sums) {
            tile.coarse.push_back({static_cast<float>(sum.x / sum.count * k_nav_spacing), static_cast<float>(sum.z / sum.count * k_nav_spacing),
                                   static_cast<u16>(sum.count), static_cast<u16>(sum.deep)});
        }
    }
    tile.coarse_first[k_coarse_side * k_coarse_side] = static_cast<u16>(tile.coarse.size());
}

void NavMap::set_tile(NavTile tile) {
    const world::CellCoord c = tile.cell;
    if (tile.region.size() != usize{k_nav_side} * k_nav_side) build_coarse(tile, m_settings.step_height);
    if (tile.floors.size() > k_max_floors) tile.floors.resize(k_max_floors);
    for (NavTile& floor : tile.floors) {
        if (floor.region.size() != usize{k_nav_side} * k_nav_side) build_coarse(floor, m_settings.step_height);
        floor.cell = c;
        floor.version = tile.version; // (one changed, all are)
    }
    tile.floor_blocks = 0;
    for (const NavTile& floor : tile.floors) {
        for (u32 k = 0; k < k_nav_side * k_nav_side; ++k) {
            if (floor.walkable[k] != 0) tile.floor_blocks |= u64{1} << block_of(k % k_nav_side, k / k_nav_side);
        }
    }
    NavTile& there = m_tiles[c];
    m_floored += (tile.floors.empty() ? 0u : 1u);
    m_floored -= (there.floors.empty() ? 0u : 1u);
    there = std::move(tile);
    ++m_version;
}

void NavMap::remove_tile(world::CellCoord cell) {
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end()) return;
    m_floored -= (it->second.floors.empty() ? 0u : 1u);
    m_tiles.erase(it);
    ++m_version;
}

void NavMap::clear() {
    m_floored = 0;
    if (!m_tiles.empty()) ++m_version;
    m_tiles.clear();
}

const NavTile* NavMap::find(world::CellCoord cell) const {
    const world::CellCoord ground = ground_of(cell);
    const auto it = m_tiles.find(ground);
    if (it == m_tiles.end()) return nullptr;
    if (ground.x == cell.x) return &it->second;
    const i64 floor = (i64{cell.x} - i64{ground.x}) / k_floor_cells;
    return floor > 0 && static_cast<usize>(floor) <= it->second.floors.size() ? &it->second.floors[static_cast<usize>(floor) - 1] : nullptr;
}

u32 NavMap::floors_at(i64 gi, i64 gj) const {
    if (m_floored == 0) return 0;
    const auto it = m_tiles.find(ground_of(cell_of_sample(gi, gj)));
    if (it == m_tiles.end() || it->second.floors.empty()) return 0;
    return (it->second.floor_blocks >> block_at(gi, gj) & 1u) != 0 ? static_cast<u32>(it->second.floors.size()) : 0u;
}

i64 NavMap::near(i64 gi, i64 gj, double y) const {
    const u32 floors = floors_at(gi, gj);
    if (floors == 0 || !std::isfinite(y)) return gi;
    i64 best = gi;
    double off = std::numeric_limits<double>::infinity();
    for (i64 f = 0; f <= i64{floors}; ++f) {
        const double d = std::fabs(static_cast<double>(sample(gi + f * k_floor_apart, gj).height) - y); // (NaN: not one)
        if (d < off) {
            off = d;
            best = gi + f * k_floor_apart;
        }
    }
    return best;
}

NavMap::Sample NavMap::sample(i64 gi, i64 gj) const {
    const world::CellCoord c = cell_of_sample(gi, gj);
    const NavTile* t = find(c);
    if (t == nullptr) return {floor_of(gi) != 0 && find(ground_of(c)) != nullptr, false, k_nan}; // (a floor there is not: known)
    const i64 i = gi - i64{c.x} * k_nav_side, j = gj - i64{c.z} * k_nav_side;
    if (i < 0 || j < 0 || i >= k_nav_side || j >= k_nav_side) return {}; // past i32's cells
    const usize k = static_cast<usize>(j) * k_nav_side + static_cast<usize>(i);
    return Sample::of(t->walkable[k], t->height[k]);
}

usize NavMap::set_links(std::span<const Link> links) {
    const auto place = [](const DVec3& p) {
        return std::fabs(p.x) <= k_max_nav_coordinate && std::fabs(p.z) <= k_max_nav_coordinate; // (false for NaN)
    };
    const auto block = [](i64 v) { return v >= 0 ? v / k_coarse_block : -((-v + k_coarse_block - 1) / k_coarse_block); };
    std::vector<Link> kept;
    std::vector<Move> moves;
    for (const Link& link : links) {
        if (kept.size() >= k_max_links) break;
        if (!place(link.from) || !place(link.to) || link.id == k_no_link) continue;
        const i64 ai = sample_of(link.from.x), aj = sample_of(link.from.z), bi = sample_of(link.to.x), bj = sample_of(link.to.z);
        if (ai == bi && aj == bj) continue;
        const double run = std::hypot(static_cast<double>(bi - ai), static_cast<double>(bj - aj)) * k_nav_spacing;
        // (Between the samples' centres: up to a sample's diagonal more than between the points.)
        if (run > static_cast<double>(k_max_link_length) + 2.0 * k_nav_spacing) continue;
        const float extra = std::isfinite(link.cost) ? std::clamp(link.cost, 0.0f, world::k_max_nav_link_cost) : 0.0f;
        kept.push_back(link);
        moves.push_back({ai, aj, bi, bj, static_cast<float>(run) + extra, extra, link.id, static_cast<float>(link.from.y), static_cast<float>(link.to.y), true, link.both_ways});
    }
    if (moves == m_link_moves) {
        m_links = std::move(kept); // (their points may differ within a sample: nothing a search sees)
        return m_links.size();
    }
    m_links = std::move(kept);
    m_link_moves = std::move(moves);
    m_leaving.clear();
    m_arriving.clear();
    m_touching.clear();
    m_link_cells.clear();
    for (const Move& there : m_link_moves) {
        const Move back{there.to_i, there.to_j, there.i, there.j, there.cost, there.extra, there.id, there.to_y, there.y, there.back, true};
        m_leaving[{there.i, there.j}].push_back(there);
        m_arriving[{there.to_i, there.to_j}].push_back(there);
        if (there.back) {
            m_leaving[{back.i, back.j}].push_back(back);
            m_arriving[{there.i, there.j}].push_back(back);
        }
        // (By block from either end, with which ways it goes.)
        m_touching[{block(there.i), block(there.j)}].push_back(there);
        m_touching[{block(back.i), block(back.j)}].push_back(back);
        m_link_cells.emplace(cell_of_sample(there.i, there.j), u8{1});
        m_link_cells.emplace(cell_of_sample(back.i, back.j), u8{1});
    }
    ++m_version;
    ++m_links_version;
    return m_links.size();
}

std::span<const NavMap::Move> NavMap::moves_at(const Moves& in, i64 i, i64 j) {
    const auto it = in.find({i, j});
    if (it == in.end()) return {};
    return it->second;
}
std::span<const NavMap::Move> NavMap::leaving(i64 gi, i64 gj) const { return moves_at(m_leaving, gi, gj); }
std::span<const NavMap::Move> NavMap::arriving(i64 gi, i64 gj) const { return moves_at(m_arriving, gi, gj); }
std::span<const NavMap::Move> NavMap::touching(i64 bi, i64 bj) const { return moves_at(m_touching, bi, bj); }

const char* to_string(SearchState state) {
    switch (state) {
    case SearchState::searching: return "searching";
    case SearchState::missing: return "missing";
    case SearchState::found: return "found";
    case SearchState::failed: return "failed";
    }
    return "failed";
}

PathSearch::PathSearch(const NavMap& map, const DVec3& from, const DVec3& to, const SearchLimits& limits)
    : m_map(map), m_from(from), m_to(to), m_limits(limits) {
    const auto place = [](const DVec3& p) {
        return std::fabs(p.x) <= k_max_nav_coordinate && std::fabs(p.z) <= k_max_nav_coordinate; // (false for NaN)
    };
    if (!place(from) || !place(to)) {
        m_state = SearchState::failed;
        m_reason = "not a place";
    }
}

bool PathSearch::snap(const DVec3& p, bool stands, i64& oi, i64& oj, bool& missing, u64& work) {
    missing = false;
    const i64 ci = NavMap::sample_of(p.x), cj = NavMap::sample_of(p.z);
    const float reach = std::isfinite(m_limits.snap_distance) ? std::clamp(m_limits.snap_distance, 0.0f, 20.0f) : 2.0f;
    const i64 r = static_cast<i64>(std::ceil(reach / k_nav_spacing));
    work += static_cast<u64>((2 * r + 1) * (2 * r + 1));
    double best = std::numeric_limits<double>::infinity(), best_dy = 0.0;
    // Counted as farther than they are: those on another storey than asked for (the roof over a wall, one stood by
    // indoors; no more than so much, for a height is given loosely, as 0), and where one stands, those more than a
    // step off (the flight of stairs one stands beside).
    constexpr double k_off = 0.8, k_far_off = 10.0;
    const double storey = static_cast<double>(m_map.settings().clearance), step = static_cast<double>(m_map.settings().step_height);
    bool best_unsure = false; // (where perhaps nobody gets: see advance())
    for (i64 dj = -r; dj <= r; ++dj) {
        for (i64 di = -r; di <= r; ++di) {
            const double x = (static_cast<double>(ci + di) + 0.5) * k_nav_spacing - p.x;
            const double z = (static_cast<double>(cj + dj) + 0.5) * k_nav_spacing - p.z;
            const double d = x * x + z * z;
            if (d > (reach + k_nav_spacing) * (reach + k_nav_spacing)) continue;
            const u32 floors = floors_at(ci + di, cj + dj);
            for (i64 f = 0; f <= i64{floors}; ++f) {
            const i64 fi = ci + di + f * k_floor_apart;
            const NavMap::Sample s = at(fi, cj + dj);
            if (!s.built) {
                // A tile within reach not built yet: waited for (the nearest
                // ground may be there).
                missing = true;
                m_missing = NavMap::ground_of(NavMap::cell_of_sample(ci + di, cj + dj));
                return false;
            }
            if (!s.walkable) continue;
            // Nearest; among equals, the one nearest in height.
            const double dy = std::isfinite(p.y) ? std::fabs(s.height - p.y) : 0.0;
            if (s.unsure && m_sure) continue;
            // (By the open side of a flight of stairs a tread within a step is not where it stands either.)
            const bool beside = dy > step || (s.shut != 0 && dy > static_cast<double>(k_side_step));
            const double off = dy > storey ? (stands ? k_far_off : k_off) : stands && beside ? k_off : 0.0;
            const double as_far = off > 0.0 ? (std::sqrt(d) + off) * (std::sqrt(d) + off) : d;
            if (as_far < best || (as_far == best && dy < best_dy)) {
                best_unsure = s.unsure;
                best = as_far;
                best_dy = dy;
                oi = fi;
                oj = cj + dj;
            }
            }
        }
    }
    m_end_unsure = m_end_unsure || (std::isfinite(best) && best_unsure);
    return std::isfinite(best);
}

bool PathSearch::unchanged() {
    if (m_map.version() == m_checked_version) return true;
    for (const auto& [cell, version] : m_read) {
        const NavTile* t = m_map.find(cell);
        if (t == nullptr || t->version != version) return false;
    }
    m_checked_version = m_map.version();
    return true;
}

void PathSearch::restart() {
    ++m_restarts;
    m_nodes = 0;
    m_read.clear();
    m_started = false;
    m_phase = Phase::search;
    m_open = {};
    m_chunks.clear();
    m_block_count = 0;
    m_tables.clear();
    m_block_of.clear();
    m_last_block = ~0u;
    m_cells.clear();
    m_path.clear();
    m_wall_todo.clear();
    m_link_from.clear();
    m_cell_links.clear();
    m_stops.clear();
    m_path_links.clear();
    m_links_known = false;
    m_flooded = false;
    m_tile_version = ~u64{0}; // (the tile last looked at read again: watched from the first sample on)
    m_coarse = CoarsePhase::none;
    m_long = false;
    m_cnodes.clear();
    m_cslots.clear();
        m_cground = 0;
    m_copen = {};
    m_cflood.clear();
    m_corridor.clear();
    m_in = nullptr;
    m_in_known = false;
}

DVec3 PathSearch::point(i64 i, i64 j) const {
    const NavMap::Sample s = m_map.sample(i, j);
    DVec3 out{(static_cast<double>(NavMap::ground_of(i)) + 0.5) * k_nav_spacing, s.height, (static_cast<double>(j) + 0.5) * k_nav_spacing};
    if (!s.aside) return out;
    const world::CellCoord c = NavMap::cell_of_sample(i, j);
    const NavTile* tile = m_map.find(c);
    if (tile == nullptr) return out;
    const u32 k = static_cast<u32>((j - i64{c.z} * k_nav_side) * k_nav_side + (i - i64{c.x} * k_nav_side));
    const auto at = std::lower_bound(tile->asides.begin(), tile->asides.end(), k, [](const NavTile::Aside& a, u32 b) { return a.sample < b; });
    if (at != tile->asides.end() && at->sample == k) {
        out.x += static_cast<double>(at->x);
        out.z += static_cast<double>(at->z);
    }
    return out;
}

SearchState PathSearch::advance(u32 nodes) {
    const SearchState out = advance_as_is(nodes);
    if (out != SearchState::failed || !m_end_unsure || m_sure || !m_started || m_nodes > m_limits.max_nodes) return out;
    // An end put where only the next tile could tell whether one gets there (a crate's top over the
    // tiles' edge), and one does not: put beside it, and searched again.
    restart();
    --m_restarts; // (nothing changed)
    m_sure = true;
    m_sure_version = m_map.version();
    m_end_unsure = false; // (m_walled_in stays: where it was asked for, it is, whatever is found beside it)
    m_reason = "";
    m_state = SearchState::searching;
    return m_state;
}

SearchState PathSearch::advance_as_is(u32 nodes) {
    if (m_state == SearchState::found || m_state == SearchState::failed) return m_state;
    m_state = SearchState::searching;
    const float step = m_map.settings().step_height + k_even;
    const u64 budget = std::max<u32>(nodes, 1);
    u64 looked = 0;
    // A tile it read rebuilt (a wall put down, the ground dug) or dropped:
    // what it knows is stale, so it starts again.
    if (m_started && (!unchanged() || m_links_version != m_map.links_version())) {
        if (m_links_version != m_map.links_version()) ++m_link_restarts;
        restart();
        m_sure = m_end_unsure = m_walled_in = false; // (as the map is now)
        if (m_restarts - m_link_restarts > k_max_restarts || m_link_restarts > 64 * k_max_restarts) {
            m_state = SearchState::failed;
            m_reason = "the ground kept changing under it";
            return m_state;
        }
    }
    const auto spent = [&] {
        m_work += looked;
        return m_state;
    };
    if (!m_started) {
        // (The map changed before the search anew began: the first may find a way now.)
        if (m_sure && m_sure_version != m_map.version()) m_sure = m_end_unsure = m_walled_in = false;
        bool missing = false;
        if (!snap(m_from, true, m_si, m_sj, missing, looked)) {
            m_state = missing ? SearchState::missing : SearchState::failed;
            m_reason = missing ? "" : "no walkable ground near the start";
            return spent();
        }
        if (!snap(m_to, false, m_gi, m_gj, missing, looked)) {
            m_state = missing ? SearchState::missing : SearchState::failed;
            m_reason = missing ? "" : "no walkable ground near the end";
            return spent();
        }
        m_started = true;
        m_links_version = m_map.links_version();
        const double apart = std::hypot(static_cast<double>(NavMap::ground_of(m_gi) - NavMap::ground_of(m_si)), static_cast<double>(m_gj - m_sj)) * k_nav_spacing;
        m_long = !m_no_long && apart >= m_limits.long_trip; // (a NaN long_trip: never)
        m_coarse = CoarsePhase::none;
        m_checked_version = m_map.version();
        seen(m_gi, m_gj); // the end's tile watched too
        seen(m_si, m_sj).g = 0.0f;
        m_open.push({0.0f, m_si, m_sj});
    }
    if (m_long && m_coarse != CoarsePhase::done && !coarse(looked, budget)) return spent();
    if (m_phase != Phase::search) {
        if (finish(looked, budget)) m_state = SearchState::found;
        return spent();
    }
    const i64 goal_i = NavMap::ground_of(m_gi);
    const auto heuristic = [&](i64 i, i64 j) {
        const double dx = static_cast<double>(std::llabs(NavMap::ground_of(i) - goal_i)), dz = static_cast<double>(std::llabs(j - m_gj));
        return static_cast<float>((std::max(dx, dz) + (std::sqrt(2.0) - 1.0) * std::min(dx, dz)) * k_nav_spacing);
    };
    const float weight = m_corridor.empty() ? k_tie_break : k_corridor_weight;
    while (!m_open.empty()) {
        if (looked >= budget) return spent();
        // (Not in a corridor: the coarse search has looked already, and the
        // corridor closes round any end.)
        if (m_nodes >= k_flood_after && !m_flooded && m_corridor.empty()) {
            // Long without reaching the end: is the end walled in? (Looked at
            // before the search goes on, within the budget; a short way never
            // pays.)
            m_flooded = true;
            m_wall_count = 1;
            seen(m_gi, m_gj).flooded = 1;
            m_wall_todo = {{m_gi, m_gj}};
        }
        if (!m_wall_todo.empty()) {
            if (end_walled_in(looked, budget)) {
                m_state = SearchState::failed;
                m_reason = "no way there (the end is walled in)";
                m_walled_in = true;
                return spent();
            }
            if (!m_wall_todo.empty()) return spent(); // (the rest of it next call)
        }
        const Node n = m_open.top();
        Seen& here = seen(n.i, n.j);
        if (here.closed != 0) {
            m_open.pop();
            continue;
        }
        if (n.i == m_gi && n.j == m_gj) {
            m_phase = Phase::walk;
            m_wi = m_gi;
            m_wj = m_gj;
            m_cells.clear();
            if (finish(looked, budget)) m_state = SearchState::found;
            return spent();
        }
        const NavMap::Sample hs = at_in(n.i, n.j);
        // Every neighbour's tile there first (else wait for it, this node
        // kept open); inside a tile, they are.
        const i64 li = n.i - i64{m_tile_cell.x} * k_nav_side, lj = n.j - i64{m_tile_cell.z} * k_nav_side;
        const bool inside = li > 0 && lj > 0 && li < k_nav_side - 1 && lj < k_nav_side - 1;
        for (int d = 0; d < 8 && !inside; ++d) {
            const NavMap::Sample s = at_in(n.i + k_di[d], n.j + k_dj[d]);
            if (!s.built) {
                m_missing = NavMap::ground_of(NavMap::cell_of_sample(n.i + k_di[d], n.j + k_dj[d]));
                m_state = SearchState::missing;
                return spent();
            }
        }
        // A link's far end too.
        const std::span<const NavMap::Move> moves = links_at(n.i, n.j) ? m_map.leaving(NavMap::ground_of(n.i), n.j) : std::span<const NavMap::Move>{};
        for (const NavMap::Move& move : moves) {
            if (!at_in(move.to_i, move.to_j).built) {
                m_missing = NavMap::ground_of(NavMap::cell_of_sample(move.to_i, move.to_j));
                m_state = SearchState::missing;
                return spent();
            }
        }
        m_open.pop();
        here.closed = 1;
        const float g = here.g;
        ++looked;
        if (++m_nodes > m_limits.max_nodes) {
            m_state = SearchState::failed;
            m_reason = "too far (searched max_nodes samples)";
            return spent();
        }
        for (int d = 0; d < 8; ++d) {
            i64 i = n.i + k_di[d];
            const i64 j = n.j + k_dj[d];
            // (Cornerwise on the one floor only: from one to another straight.)
            NavMap::Sample s;
            if (d < 4) i = onto(hs, i, j, s);
            else s = at_in(i, j);
            // (From deep water to deep water no step is too high: the bed is swum over.)
            const auto steps = [&](const NavMap::Sample& to) {
                return (hs.deep && to.deep) || std::fabs(to.height - hs.height) <= NavMap::step_between(hs, to, step);
            };
            if (!s.walkable || !steps(s) || (d < 4 && apart(hs, s, d))) continue;
            if (d >= 4) {
                // No corner cut past a blocked sample (or a step too high).
                const NavMap::Sample a = at_in(n.i + k_di[d], n.j), b = at_in(n.i, n.j + k_dj[d]);
                if (!a.walkable || !b.walkable || !steps(a) || !steps(b) || corner_aside(hs, s, a, b) || corner_apart(hs, s, a, b, d)) continue;
            }
            // (Into deep water: swum, k_swim_cost times as far.)
            const float run = static_cast<float>((d >= 4 ? std::sqrt(2.0) : 1.0) * k_nav_spacing) * (s.deep ? k_swim_cost : 1.0f);
            const float cost = g + run + (hs.deep && s.deep ? 0.0f : std::fabs(s.height - hs.height));
            Seen& there = seen(i, j); // (may make a block: `here` is not used after)
            if (there.closed != 0 || there.g <= cost) continue;
            there.g = cost;
            there.from = static_cast<u8>(d);
            there.floor = static_cast<u8>(NavMap::floor_of(n.i));
            m_open.push({cost + heuristic(i, j) * weight, i, j});
        }
        // The links that leave here: each a move to its far end. (A link is a
        // short cut the straight-line guess does not know of: with links the
        // way found may be a little longer than the shortest there is.)
        for (const NavMap::Move& move : moves) {
            if (m_map.near(move.i, move.j, static_cast<double>(move.y)) != n.i) continue; // (from another floor)
            const i64 to_i = m_map.near(move.to_i, move.to_j, static_cast<double>(move.to_y));
            const NavMap::Sample s = at_in(to_i, move.to_j);
            if (!s.walkable) continue;
            const float cost = g + move.cost + std::fabs(s.height - hs.height);
            Seen& there = seen(to_i, move.to_j);
            if (there.closed != 0 || there.g <= cost) continue;
            there.g = cost;
            there.from = 8;
            m_link_from[static_cast<u64>(reinterpret_cast<std::uintptr_t>(&there))] = {n.i, n.j, move.id};
            m_open.push({cost + heuristic(to_i, move.to_j) * weight, to_i, move.to_j});
        }
    }
    if (!m_corridor.empty()) {
        // No way in the corridor, though its regions join (a move taken one
        // way only): searched over all the samples, as a short way is.
        restart();
        m_no_long = true;
        m_state = SearchState::searching;
        return spent();
    }
    m_state = SearchState::failed;
    m_reason = "no way there";
    return spent();
}

bool PathSearch::links_at(i64 i, i64 j) {
    if (!m_map.has_links()) return false;
    const world::CellCoord c = NavMap::ground_of(NavMap::cell_of_sample(i, j));
    if (!m_links_known || !(c == m_links_cell)) {
        m_links_cell = c;
        m_links_here = m_map.links_in(c);
        m_links_known = true;
    }
    return m_links_here;
}

NavMap::Sample PathSearch::at_in(i64 i, i64 j) {
    if (m_corridor.empty()) return at(i, j);
    const world::CellCoord c = NavMap::cell_of_sample(i, j);
    if (!m_in_known || !(c == m_in_cell)) {
        const auto it = m_corridor.find(c);
        m_in = it != m_corridor.end() ? &it->second : nullptr;
        m_in_cell = c;
        m_in_known = true;
    }
    const NavMap::Sample out{true, false, 0.0f, false};
    if (m_in == nullptr) return out;
    NavMap::Sample s = at(i, j);
    if (!s.built) return out; // (its tile gone: the search starts again, next call)
    if (!s.walkable) return s;
    const i64 li = i - i64{c.x} * k_nav_side, lj = j - i64{c.z} * k_nav_side;
    const usize k = static_cast<usize>(lj) * k_nav_side + static_cast<usize>(li);
    const usize b = static_cast<usize>(lj / k_coarse_block) * k_coarse_side + static_cast<usize>(li / k_coarse_block);
    const usize id = usize{m_tile->coarse_first[b]} + m_tile->region[k] - 1;
    if (m_tile->region[k] == 0 || id >= m_in->size() || (*m_in)[id] == 0) s.walkable = false;
    return s;
}

bool PathSearch::coarse_of(i64 i, i64 j, CoarseAt& out) {
    const NavMap::Sample s = at(i, j);
    if (!s.built || !s.walkable) return false;
    const world::CellCoord c = NavMap::cell_of_sample(i, j);
    const i64 li = i - i64{c.x} * k_nav_side, lj = j - i64{c.z} * k_nav_side;
    const usize k = static_cast<usize>(lj) * k_nav_side + static_cast<usize>(li);
    const usize b = static_cast<usize>(lj / k_coarse_block) * k_coarse_side + static_cast<usize>(li / k_coarse_block);
    if (m_tile->region[k] == 0) return false;
    out = {c, static_cast<u16>(m_tile->coarse_first[b] + m_tile->region[k] - 1)};
    return true;
}

DVec3 PathSearch::coarse_point(const CoarseAt& at) {
    const NavTile* t = m_map.find(at.cell);
    if (t == nullptr || at.id >= t->coarse.size()) return {};
    return {static_cast<double>(NavMap::ground_of(at.cell).x) * world::k_cell_size + t->coarse[at.id].x, 0.0,
            static_cast<double>(at.cell.z) * world::k_cell_size + t->coarse[at.id].z};
}

u32& PathSearch::coarse_slot(const CoarseAt& at) {
    std::vector<u32>& slots = m_cslots[at.cell];
    if (slots.empty() && NavMap::ground_of(at.cell) == at.cell) ++m_cground;
    if (slots.size() <= at.id) {
        const NavTile* t = m_map.find(at.cell);
        slots.resize(std::max<usize>(t != nullptr ? t->coarse.size() : 0, usize{at.id} + 1), 0);
    }
    return slots[at.id];
}

bool PathSearch::coarse_neighbours(const CoarseAt& from, std::vector<CoarseAt>& out, bool back) {
    out.clear();
    m_cextra.clear();
    const NavTile* src = m_map.find(from.cell);
    if (src == nullptr || from.id >= src->coarse.size()) return true; // (gone: the search starts again, next call)
    const usize blocks = usize{k_coarse_side} * k_coarse_side;
    const usize b = static_cast<usize>(std::upper_bound(src->coarse_first.begin(), src->coarse_first.begin() + blocks + 1, from.id) -
                                       src->coarse_first.begin()) - 1;
    const u8 r = static_cast<u8>(from.id - src->coarse_first[b] + 1);
    const i64 l0 = static_cast<i64>(b % k_coarse_side) * k_coarse_block, m0 = static_cast<i64>(b / k_coarse_side) * k_coarse_block;
    const i64 gi0 = i64{from.cell.x} * k_nav_side + l0, gj0 = i64{from.cell.z} * k_nav_side + m0;
    const float step = m_map.settings().step_height + k_even;
    const i64 last = k_coarse_block - 1;
    const bool floored = floors_at(gi0, gj0) != 0; // (a floor may be left for another anywhere in the block)
    for (i64 lj = 0; lj <= last; ++lj) {
        for (i64 li = 0; li <= last; ++li) {
            if (!floored && lj != 0 && lj != last && li != 0 && li != last) {
                li = last - 1; // (to the row's far edge)
                continue;
            }
            if (src->region[static_cast<usize>(m0 + lj) * k_nav_side + static_cast<usize>(l0 + li)] != r) continue;
            const i64 gi = gi0 + li, gj = gj0 + lj;
            const NavMap::Sample s = at(gi, gj);
            for (int d = 0; d < 8; ++d) {
                const i64 ti = li + k_di[d], tj = lj + k_dj[d];
                const bool within = ti >= 0 && tj >= 0 && ti <= last && tj <= last;
                if (within && (!floored || d >= 4)) continue; // inside the block: the same region or none
                if (within) {
                    // (On along the same floor: no other region, and no other floor.)
                    const usize k = static_cast<usize>(m0 + tj) * k_nav_side + static_cast<usize>(l0 + ti);
                    if (src->region[k] == r && std::fabs(src->height[k] - s.height) <= m_map.settings().step_height && ((src->walkable[k] >> 2 & 15u) | s.shut) == 0) continue;
                }
                i64 on = gi + k_di[d];
                NavMap::Sample t;
                if (d < 4) on = onto(s, on, gj + k_dj[d], t);
                else t = at(on, gj + k_dj[d]);
                if (!t.built) {
                    m_missing = NavMap::ground_of(NavMap::cell_of_sample(gi + k_di[d], gj + k_dj[d]));
                    return false;
                }
                if (!t.walkable) continue;
                NavMap::Sample a = t, c = t;
                if (d >= 4) {
                    a = at(gi + k_di[d], gj);
                    c = at(gi, gj + k_dj[d]);
                    if (!a.built || !c.built) {
                        m_missing = !a.built ? NavMap::cell_of_sample(gi + k_di[d], gj) : NavMap::cell_of_sample(gi, gj + k_dj[d]);
                        return false;
                    }
                }
                if (!linked(s, t, a, c, d, step)) continue;
                CoarseAt to;
                if (coarse_of(on, gj + k_dj[d], to) && !(to == from) && std::find(out.begin(), out.end(), to) == out.end()) out.push_back(to);
            }
        }
    }
    m_cextra.assign(out.size(), 0.0f);
    // The regions at the far ends of the links that leave this one (`back`:
    // that come to it), each with what the link costs on top. (As the links
    // go: the fine search takes them the same ways, so the coarse map joins
    // no less than there is.)
    if (m_map.has_links() && m_map.links_in(NavMap::ground_of(from.cell))) {
        for (const NavMap::Move& move : m_map.touching(NavMap::ground_of(gi0) / k_coarse_block, gj0 / k_coarse_block)) {
            if (!(back ? move.back : move.there)) continue;
            const i64 li = m_map.near(move.i, move.j, static_cast<double>(move.y)) - gi0, lj = move.j - gj0;
            if (li < 0 || lj < 0 || li > last || lj > last) continue;
            if (src->region[static_cast<usize>(m0 + lj) * k_nav_side + static_cast<usize>(l0 + li)] != r) continue;
            if (!at(move.to_i, move.to_j).built) {
                m_missing = NavMap::ground_of(NavMap::cell_of_sample(move.to_i, move.to_j));
                return false;
            }
            CoarseAt to;
            if (!coarse_of(m_map.near(move.to_i, move.to_j, static_cast<double>(move.to_y)), move.to_j, to) || to == from) continue;
            const auto known = std::find(out.begin(), out.end(), to);
            if (known == out.end()) {
                out.push_back(to);
                m_cextra.push_back(move.extra);
            } else {
                float& extra = m_cextra[static_cast<usize>(known - out.begin())];
                extra = std::min(extra, move.extra);
            }
        }
    }
    return true;
}

void PathSearch::make_corridor(u32 end) {
    // The way's blocks and the blocks round them: every region of each.
    m_corridor.clear();
    const usize blocks = usize{k_coarse_side} * k_coarse_side;
    for (u32 k = end; k != ~0u; k = m_cnodes[k].from) {
        const CoarseAt& n = m_cnodes[k].at;
        const NavTile* t = m_map.find(n.cell);
        if (t == nullptr) continue;
        const i64 b = std::upper_bound(t->coarse_first.begin(), t->coarse_first.begin() + blocks + 1, n.id) - t->coarse_first.begin() - 1;
        const i64 bi = i64{NavMap::ground_of(n.cell).x} * k_coarse_side + b % k_coarse_side, bj = i64{n.cell.z} * k_coarse_side + b / k_coarse_side;
        for (i64 dj = -1; dj <= 1; ++dj) {
            for (i64 di = -1; di <= 1; ++di) {
                const world::CellCoord c = NavMap::cell_of_sample((bi + di) * k_coarse_block, (bj + dj) * k_coarse_block);
                const NavTile* ground = m_map.find(c);
                if (ground == nullptr) continue;
                const i64 lb = (bj + dj - i64{c.z} * k_coarse_side) * k_coarse_side + (bi + di - i64{c.x} * k_coarse_side);
                if (lb < 0 || lb >= static_cast<i64>(blocks)) continue; // past i32's cells
                for (usize f = 0; f <= ground->floors.size(); ++f) {
                    const NavTile& near = f == 0 ? *ground : ground->floors[f - 1];
                    const u16 first = near.coarse_first[static_cast<usize>(lb)], end_of = near.coarse_first[static_cast<usize>(lb) + 1];
                    if (first == end_of) continue;
                    std::vector<u8>& in = m_corridor[{static_cast<i32>(i64{c.x} + static_cast<i64>(f) * k_floor_cells), c.z}];
                    in.resize(near.coarse.size(), 0);
                    for (u16 id = first; id < end_of; ++id) in[id] = 1;
                }
            }
        }
    }
    // Only the corridor's tiles watched from here on (the coarse search read
    // many more: one of those rebuilt changes nothing of it).
    m_read.clear();
    for (const auto& [c, in] : m_corridor) {
        if (const NavTile* t = m_map.find(c)) m_read.emplace(NavMap::ground_of(c), t->version);
    }
    m_in = nullptr;
    m_in_known = false;
    m_cnodes = {};
    m_cslots = {};
    m_cground = 0;
    m_copen = {};
    m_cflood = {};
}

bool PathSearch::coarse(u64& looked, u64 budget) {
    if (m_coarse == CoarsePhase::none) {
        if (!coarse_of(m_si, m_sj, m_cstart) || !coarse_of(m_gi, m_gj, m_cgoal)) {
            m_long = false; // (never: both ends stand on walkable samples)
            return true;
        }
        m_cslots.clear();
        m_cground = 0;
        m_cnodes.clear();
        m_cflood.assign(1, m_cgoal);
        coarse_slot(m_cgoal) = 1;
        m_coarse = CoarsePhase::walled;
    }
    if (m_coarse == CoarsePhase::walled) {
        // The regions one can reach the end from: if they close, few, without
        // the start's, there is no way there (known at once, and without the
        // start's side of the world looked over). Ground not built: not known.
        usize reached = 0;
        for (const auto& [c, slots] : m_cslots) reached += static_cast<usize>(std::count(slots.begin(), slots.end(), 1u));
        bool open = false;
        while (!m_cflood.empty() && !open) {
            if (looked >= budget) return false;
            const CoarseAt here = m_cflood.back();
            m_cflood.pop_back();
            looked += k_coarse_work;
            ++m_coarse_nodes;
            if (here == m_cstart || !coarse_neighbours(here, m_cscratch, true)) {
                open = true;
                break;
            }
            for (const CoarseAt& to : m_cscratch) {
                u32& slot = coarse_slot(to);
                if (slot != 0) continue;
                slot = 1;
                if (++reached > k_coarse_walled) open = true;
                m_cflood.push_back(to);
            }
        }
        if (!open) {
            m_state = SearchState::failed;
            m_reason = "no way there (the end is walled in)";
            m_walled_in = true;
            return false;
        }
        m_cflood.clear();
        m_cslots.clear();
        m_cground = 0;
        m_cnodes.assign(1, CoarseNode{m_cstart, ~0u, 0.0f, 0});
        coarse_slot(m_cstart) = 1;
        m_copen = {};
        m_copen.push({0.0f, 0});
        m_coarse = CoarsePhase::search;
    }
    const DVec3 a = coarse_point(m_cstart), goal = coarse_point(m_cgoal);
    const double line = std::max(1e-6, std::hypot(goal.x - a.x, goal.z - a.z));
    while (!m_copen.empty()) {
        if (looked >= budget) return false;
        const u32 k = m_copen.top().node;
        if (m_cnodes[k].closed != 0) {
            m_copen.pop();
            continue;
        }
        const CoarseAt here = m_cnodes[k].at;
        if (here == m_cgoal) {
            for (u32 n = k; n != ~0u; n = m_cnodes[n].from) looked += 4; // (the corridor's making, about)
            make_corridor(k);
            m_coarse = CoarsePhase::done;
            return true;
        }
        if (!coarse_neighbours(here, m_cscratch)) {
            m_state = SearchState::missing; // (this region kept open)
            return false;
        }
        m_copen.pop();
        m_cnodes[k].closed = 1;
        looked += k_coarse_work;
        ++m_coarse_nodes;
        if (m_cground > m_limits.max_long_tiles) { // (a building's floors are no way farther)
            m_state = SearchState::failed;
            m_reason = "too far (searched max_long_tiles tiles)";
            return false;
        }
        const DVec3 p = coarse_point(here);
        const float g = m_cnodes[k].g;
        for (usize n = 0; n < m_cscratch.size(); ++n) {
            const CoarseAt to = m_cscratch[n];
            const NavTile* t = m_map.find(to.cell);
            if (t == nullptr || to.id >= t->coarse.size()) continue;
            const DVec3 q = coarse_point(to);
            const NavTile::Region& region = t->coarse[to.id];
            // (Swum by the share of it that is deep: a pond's edge is not as cheap as its bank.)
            const float swum = region.samples > 0 ? static_cast<float>(region.deep) / static_cast<float>(region.samples) : 0.0f;
            const float cost = g + static_cast<float>(std::hypot(q.x - p.x, q.z - p.z)) * (1.0f + (k_swim_cost - 1.0f) * swum) + m_cextra[n];
            u32& slot = coarse_slot(to);
            if (slot == 0) {
                m_cnodes.push_back({to, k, cost, 0});
                slot = static_cast<u32>(m_cnodes.size());
            } else {
                CoarseNode& known = m_cnodes[slot - 1];
                if (known.closed != 0 || known.g <= cost) continue;
                known.g = cost;
                known.from = k;
            }
            const double off = std::fabs((q.x - a.x) * (goal.z - a.z) - (q.z - a.z) * (goal.x - a.x)) / line;
            // (As the blocks are stepped, eight ways: a straight-line estimate
            // is up to 8% under every way there is off the axes, and the
            // search then looks over an ellipse of the map for it.)
            const double hx = std::fabs(goal.x - q.x), hz = std::fabs(goal.z - q.z);
            const float h = static_cast<float>(std::max(hx, hz) + (std::sqrt(2.0) - 1.0) * std::min(hx, hz));
            m_copen.push({cost + h * k_tie_break + static_cast<float>(off) * k_coarse_line, slot - 1});
        }
    }
    m_state = SearchState::failed;
    m_reason = "no way there";
    return false;
}

PathSearch::Seen& PathSearch::seen(i64 i, i64 j) {
    const world::CellCoord c = NavMap::cell_of_sample(i, j);
    if (m_last_block == ~0u || !(c == m_last_cell)) {
        const auto [it, added] = m_block_of.try_emplace(c, static_cast<u32>(m_tables.size()));
        if (added) m_tables.emplace_back().fill(~0u);
        m_last_cell = c;
        m_last_block = it->second;
    }
    const usize li = static_cast<usize>(std::clamp<i64>(i - i64{c.x} * k_nav_side, 0, k_nav_side - 1));
    const usize lj = static_cast<usize>(std::clamp<i64>(j - i64{c.z} * k_nav_side, 0, k_nav_side - 1));
    u32& block = m_tables[m_last_block][(lj / k_coarse_block) * k_coarse_side + li / k_coarse_block];
    constexpr usize k_block = usize{k_coarse_block} * k_coarse_block;
    if (block == ~0u) {
        // (Blocks by the chunk: one allocation for k_chunk of them, and what
        // is handed out of a chunk never moves.)
        if (m_block_count % k_chunk == 0) m_chunks.push_back(std::make_unique<Seen[]>(k_chunk * k_block));
        block = m_block_count++;
    }
    return m_chunks[block / k_chunk][(block % k_chunk) * k_block + (lj % k_coarse_block) * k_coarse_block + li % k_coarse_block];
}

bool PathSearch::end_walled_in(u64& looked, u64 budget) {
    // The samples from which one can reach the end (each move looked at as
    // the search would take it, into the sample it comes to): if they close
    // within k_walled_in samples without the start, there is no way there,
    // found now and not after the whole search space (a million samples) is
    // looked at. Ground not built yet: not known (the search finds out).
    // Done (or given up), m_wall_todo is left empty.
    const float step = m_map.settings().step_height + k_even;
    const auto give_up = [&] {
        m_wall_todo = {};
        return false;
    };
    while (!m_wall_todo.empty()) {
        if (looked >= budget) return false;
        const auto [ci, cj] = m_wall_todo.back();
        m_wall_todo.pop_back();
        ++looked;
        if (ci == m_si && cj == m_sj) return give_up();
        const NavMap::Sample to = at(ci, cj);
        for (int d = 0; d < 8; ++d) {
            i64 i = ci + k_di[d];
            const i64 j = cj + k_dj[d];
            NavMap::Sample from;
            if (d < 4) i = onto(to, i, j, from);
            else from = at(i, j);
            if (!from.built) return give_up();
            if (!from.walkable) continue;
            // The search's move from `from` into `to`, as it checks it.
            const auto steps = [&](const NavMap::Sample& next) {
                return (from.deep && next.deep) || std::fabs(next.height - from.height) <= NavMap::step_between(from, next, step);
            };
            if (!steps(to) || (d < 4 && apart(to, from, d))) continue;
            if (d >= 4) {
                const NavMap::Sample a = at(ci, j), b = at(i, cj); // (the move's corners, from either end)
                if (!a.walkable || !b.walkable || !steps(a) || !steps(b) || corner_aside(from, to, a, b) || corner_apart(to, from, b, a, d)) continue;
            }
            Seen& mark = seen(i, j);
            if (mark.flooded != 0) continue;
            mark.flooded = 1;
            if (++m_wall_count > k_walled_in) return give_up(); // open enough: the search finds out
            m_wall_todo.emplace_back(i, j);
        }
        // And the links that come here: from their other ends.
        if (!links_at(ci, cj)) continue;
        for (const NavMap::Move& move : m_map.arriving(NavMap::ground_of(ci), cj)) {
            if (m_map.near(move.to_i, move.to_j, static_cast<double>(move.to_y)) != ci) continue; // (to another floor)
            const i64 by = m_map.near(move.i, move.j, static_cast<double>(move.y));
            const NavMap::Sample from = at(by, move.j);
            if (!from.built) return give_up();
            if (!from.walkable || !to.walkable) continue;
            Seen& mark = seen(by, move.j);
            if (mark.flooded != 0) continue;
            mark.flooded = 1;
            if (++m_wall_count > k_walled_in) return give_up();
            m_wall_todo.emplace_back(by, move.j);
        }
    }
    return true;
}

NavMap::Sample PathSearch::at(i64 i, i64 j) {
    const world::CellCoord c = NavMap::cell_of_sample(i, j);
    if (m_tile_version != m_map.version() || !(c == m_tile_cell)) {
        m_tile = m_map.find(c);
        m_tile_cell = c;
        m_tile_version = m_map.version();
        if (m_tile != nullptr) m_read.try_emplace(NavMap::ground_of(c), m_tile->version); // (a floor's version is its tile's)
        // (A floor: its tile watched as well, where there is one but not the floor.)
        m_no_floor = false;
        const world::CellCoord ground = NavMap::ground_of(c);
        if (ground.x != c.x && m_tile == nullptr) {
            const NavTile* own = m_map.find(ground);
            m_no_floor = own != nullptr;
            if (own != nullptr) m_read.try_emplace(ground, own->version);
        }
    }
    if (m_tile == nullptr) return {m_no_floor, false, k_nan};
    const i64 li = i - i64{c.x} * k_nav_side, lj = j - i64{c.z} * k_nav_side;
    if (li < 0 || lj < 0 || li >= k_nav_side || lj >= k_nav_side) return {};
    const usize k = static_cast<usize>(lj) * k_nav_side + static_cast<usize>(li);
    return NavMap::Sample::of(m_tile->walkable[k], m_tile->height[k]);
}

u32 PathSearch::floors_at(i64 i, i64 j) {
    if (!m_map.has_floors()) return 0;
    const world::CellCoord c = NavMap::ground_of(NavMap::cell_of_sample(i, j));
    if (m_floors_version != m_map.version() || !(c == m_floors_cell)) {
        m_floors_cell = c;
        m_floors_version = m_map.version();
        const NavTile* t = m_map.find(c);
        m_floors_there = t != nullptr ? static_cast<u32>(t->floors.size()) : 0u;
        m_floors_blocks = t != nullptr ? t->floor_blocks : 0u;
    }
    return m_floors_there != 0 && (m_floors_blocks >> block_at(i, j) & 1u) != 0 ? m_floors_there : 0u;
}

i64 PathSearch::onto(const NavMap::Sample& from, i64 i, i64 j, NavMap::Sample& s) {
    s = at_in(i, j);
    const float step = m_map.settings().step_height + k_even;
    const auto steps_to = [&](const NavMap::Sample& to) { return to.walkable && steps(from, to, step); };
    const u32 floors = floors_at(i, j);
    if (floors == 0 && NavMap::floor_of(i) == 0) return i;
    if (steps_to(s)) return i;
    const i64 ground = NavMap::ground_of(i);
    for (i64 f = 0; f <= i64{floors}; ++f) {
        const i64 other = ground + f * k_floor_apart;
        if (other == i) continue;
        const NavMap::Sample t = at_in(other, j);
        if (!steps_to(t)) continue;
        s = t;
        return other;
    }
    return i;
}

bool PathSearch::clear_line(i64 ai, i64 aj, i64 bi, i64 bj) const {
    // Every sample the segment between the centres passes through (both at
    // a corner) walkable, no step between them too high.
    const float step = m_map.settings().step_height + k_even;
    const i64 across = NavMap::ground_of(bi) - NavMap::ground_of(ai);
    const double dx = static_cast<double>(across), dz = static_cast<double>(bj - aj);
    const i64 si = dx > 0 ? 1 : -1, sj = dz > 0 ? 1 : -1;
    const double tx = dx != 0 ? 1.0 / std::fabs(dx) : std::numeric_limits<double>::infinity();
    const double tz = dz != 0 ? 1.0 / std::fabs(dz) : std::numeric_limits<double>::infinity();
    double nx = tx * 0.5, nz = tz * 0.5; // the next boundaries along the segment (0 to 1)
    i64 i = ai, j = aj;
    NavMap::Sample last = m_map.sample(i, j);
    // (All of it dry or all of it swum, as it starts: a path is not pulled straight across
    // water it went round, nor out of the water it crosses and back.)
    const bool swum = last.deep;
    // (Nor through a doorway one passes aside of the samples' middles: its spots are corners.)
    if (last.aside && (std::llabs(across) > 1 || std::llabs(bj - aj) > 1)) return false;
    const auto ok = [&](i64 ci, i64 cj, const NavMap::Sample& from, int way) { // (`way`: 0 to 3, straight there)
        const NavMap::Sample s = m_map.sample(ci, cj);
        return s.walkable && !s.aside && s.deep == swum && (swum || std::fabs(s.height - from.height) <= NavMap::step_between(from, s, step)) && !apart(from, s, way);
    };
    const int along_x = si > 0 ? 0 : 1, along_z = sj > 0 ? 2 : 3;
    // From one floor to another as the search goes: straight only.
    const auto on = [&](i64 ci, i64 cj, int way) {
        if (ok(ci, cj, last, way)) return ci;
        const i64 ground = NavMap::ground_of(ci);
        for (i64 f = 0, floors = i64{m_map.floors_at(ci, cj)}; f <= floors; ++f) {
            if (ok(ground + f * k_floor_apart, cj, last, way)) return ground + f * k_floor_apart;
        }
        return ci;
    };
    const i64 end_i = NavMap::ground_of(bi);
    while (NavMap::ground_of(i) != end_i || j != bj) {
        if (std::fabs(nx - nz) < 1e-12) {
            // Through a corner: both sides must be clear.
            if (!ok(i + si, j, last, along_x) || !ok(i, j + sj, last, along_z)) return false;
            const NavMap::Sample past = m_map.sample(i + si, j), beside = m_map.sample(i, j + sj);
            i += si;
            j += sj;
            const NavMap::Sample there = m_map.sample(i, j);
            if (!there.walkable || there.aside || there.deep != swum || (!swum && !(std::fabs(there.height - last.height) <= NavMap::step_between(there, last, step))) || apart(past, there, along_z) || apart(beside, there, along_x)) return false;
            last = there;
            nx += tx;
            nz += tz;
            continue;
        }
        const int way = nx < nz ? along_x : along_z;
        if (nx < nz) {
            i = on(i + si, j, way);
            nx += tx;
        } else {
            j += sj;
            i = on(i, j, way);
            nz += tz;
        }
        if (!ok(i, j, last, way)) return false;
        last = m_map.sample(i, j);
    }
    return i == bi;
}

bool PathSearch::finish(u64& looked, u64 budget) {
    if (m_phase == Phase::walk) {
        // The samples from the end back to the start.
        while (looked < budget) {
            m_cells.push_back({m_wi, m_wj});
            ++looked;
            const Seen& mark = seen(m_wi, m_wj);
            const u8 from = mark.from;
            const auto by = from == 8 ? m_link_from.find(static_cast<u64>(reinterpret_cast<std::uintptr_t>(&mark))) : m_link_from.end();
            m_cell_links.push_back(by != m_link_from.end() ? by->second.id : k_no_link);
            if (from > 8 || (from == 8 && by == m_link_from.end()) || m_cells.size() > usize{m_nodes} + 1) { // the start (or, never, a loop)
                m_cell_links.back() = k_no_link;
                std::reverse(m_cells.begin(), m_cells.end());
                std::reverse(m_cell_links.begin(), m_cell_links.end());
                // Each cell's next one reached by a link (no line is pulled straight past one).
                m_stops.assign(m_cells.size(), static_cast<u32>(m_cells.size()));
                for (usize k = m_cells.size() - 1; k-- > 0;) {
                    m_stops[k] = m_cell_links[k + 1] != k_no_link ? static_cast<u32>(k + 1) : m_stops[k + 1];
                }
                m_path.clear();
                m_path_links.assign(1, k_no_link);
                m_path.push_back(point(m_cells[0].first, m_cells[0].second));
                m_anchor = 0;
                m_best = 1;
                m_k = 2;
                m_far_tried = false;
                m_phase = Phase::pull;
                break;
            }
            if (from == 8) {
                m_wi = by->second.i;
                m_wj = by->second.j;
                continue;
            }
            m_wi = NavMap::ground_of(m_wi) - k_di[from] + i64{mark.floor} * k_floor_apart;
            m_wj -= k_dj[from];
        }
        if (m_phase == Phase::walk) return false;
    }
    // Pulled straight: from each corner, as far along as the way is clear
    // (each line looked along costs its length). The lookahead's farthest
    // sample is looked at first: clear (open ground, most of a long way), the
    // corner goes there at once, one line looked along, not the lookahead's
    // every line (sixty-odd times the work).
    while (m_anchor + 1 < m_cells.size()) {
        if (looked >= budget) return false;
        // A link next: a corner at its far end, as it is (never pulled straight).
        const usize stop = m_stops[m_anchor];
        if (stop == m_anchor + 1) {
            m_path.push_back(point(m_cells[stop].first, m_cells[stop].second));
            m_path_links.push_back(m_cell_links[stop]);
            ++looked;
            m_anchor = stop;
            m_best = m_anchor + 1;
            m_k = m_anchor + 2;
            m_far_tried = false;
            continue;
        }
        const usize last = stop - 1; // the end, or where the next link is taken from
        if (!m_far_tried) {
            m_far_tried = true;
            const usize far = std::min(last, m_anchor + k_lookahead);
            if (far > m_anchor + 1) {
                const auto [ai, aj] = m_cells[m_anchor];
                const auto [bi, bj] = m_cells[far];
                looked += static_cast<u64>(std::llabs(NavMap::ground_of(bi) - NavMap::ground_of(ai)) + std::llabs(bj - aj)) + 1;
                if (clear_line(ai, aj, bi, bj)) {
                    m_best = far;
                    m_k = far + 1; // (past the lookahead or the end: the corner goes there)
                    continue;
                }
            }
        }
        if (m_k <= last && m_k <= m_anchor + k_lookahead) {
            const auto [ai, aj] = m_cells[m_anchor];
            const auto [bi, bj] = m_cells[m_k];
            looked += static_cast<u64>(std::llabs(NavMap::ground_of(bi) - NavMap::ground_of(ai)) + std::llabs(bj - aj)) + 1;
            if (clear_line(ai, aj, bi, bj)) {
                m_best = m_k++;
                continue;
            }
        }
        m_path.push_back(point(m_cells[m_best].first, m_cells[m_best].second));
        m_path_links.push_back(k_no_link);
        m_anchor = m_best;
        m_best = m_anchor + 1;
        m_k = m_anchor + 2;
        m_far_tried = false;
    }
    // Collinear corners left by the lookahead's limit: merged.
    const float step = m_map.settings().step_height + k_even;
    std::vector<DVec3> merged;
    std::vector<u32> merged_links;
    for (usize n = 0; n < m_path.size(); ++n) {
        const DVec3& p = m_path[n];
        // (A link's ends stay corners.)
        if (merged.size() >= 2 && m_path_links[n] == k_no_link && merged_links.back() == k_no_link) {
            const DVec3 a = merged[merged.size() - 2], b = merged.back();
            const double cross = (b.x - a.x) * (p.z - a.z) - (b.z - a.z) * (p.x - a.x);
            if (std::fabs(cross) < 1e-9 && std::fabs(b.y - a.y) <= step && std::fabs(p.y - b.y) <= step) {
                merged.back() = p;
                continue;
            }
        }
        merged.push_back(p);
        merged_links.push_back(m_path_links[n]);
    }
    looked += m_path.size();
    m_path = std::move(merged);
    m_path_links = std::move(merged_links);
    m_cells = {};
    m_cell_links = {};
    m_stops = {};
    m_link_from = {};
    m_read.clear();
    m_chunks.clear();
    m_block_count = 0;
    m_tables.clear();
    m_block_of.clear();
    m_last_block = ~0u;
    m_open = {};
    return true;
}

double PathSearch::length() const {
    double total = 0.0;
    for (usize k = 1; k < m_path.size(); ++k) total += giant::length(m_path[k] - m_path[k - 1]);
    return total;
}

} // namespace giant::nav
