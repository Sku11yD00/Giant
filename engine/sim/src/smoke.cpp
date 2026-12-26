#include "giant/sim/smoke.h"

#include <algorithm>
#include <cmath>

#include "giant/sim/physics.h"

namespace giant::sim {

namespace {

constexpr float k_share = 0.15f;      // of the difference that goes to each neighbour a pass at most (stable under 1/6)
constexpr float k_mixes = 2.0f;       // square metres a second: how fast it evens out in a room's own stir
constexpr float k_rise = 1.2f;        // m/s, up, for one as hot as a fire's
constexpr float k_most_moved = 0.9f;  // of what a cell holds, a pass
constexpr u32 k_most_passes = 8;      // a step: as many as its evening out takes, all while it is pressed thicker than full
constexpr float k_full = 1.0f;
constexpr float k_edge = 0.06f;       // a cell this thick or more goes on into empty ones
constexpr float k_open_fades = 4.0f;  // times as fast with nothing over it
constexpr double k_sky = 25.0;        // metres looked up for a roof
constexpr i32 k_most_reach = 512;     // cells from its source, each way

constexpr std::array<std::array<i32, 3>, 6> k_sides{{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};

bool good(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

} // namespace

DVec3 Smoke::place(const Cloud& c, const Key& k) {
    const double s = c.cell;
    return c.origin + DVec3{k.x * s, k.y * s, k.z * s};
}

Smoke::Key Smoke::key_of(const Cloud& c, const DVec3& at) {
    const auto of = [&c](double v) {
        return static_cast<i32>(std::clamp(std::floor(v / static_cast<double>(c.cell) + 0.5), -1.0e6, 1.0e6));
    };
    const DVec3 d = at - c.origin;
    return {of(d.x), of(d.y), of(d.z)};
}

void Smoke::drop_thinnest() {
    const auto amount = [](const Cloud& c) {
        float sum = c.rate * c.left;
        for (const Node& n : c.nodes) sum += n.density;
        return sum * c.cell * c.cell * c.cell;
    };
    const auto least = std::min_element(m_clouds.begin(), m_clouds.end(), [&](const Cloud& a, const Cloud& b) { return amount(a) < amount(b); });
    m_cells -= static_cast<u32>(least->nodes.size());
    m_clouds.erase(least);
}

SmokeId Smoke::add(const SmokeDesc& desc) {
    if (!good(desc.at) || !(desc.volume > 0.0f) || !std::isfinite(desc.volume) || !std::isfinite(desc.seconds) || desc.seconds < 0.0f ||
        !std::isfinite(desc.cell) || desc.cell < 0.0f || !std::isfinite(desc.rise) || !(desc.fades > 0.0f) || m_settings.max_clouds == 0) {
        return 0;
    }
    while (!m_clouds.empty() && (m_clouds.size() >= m_settings.max_clouds || m_cells + std::min(k_room, m_settings.max_cells) > m_settings.max_cells)) drop_thinnest();
    Cloud c;
    c.id = m_next++;
    if (m_next == 0) m_next = 1;
    c.desc = desc;
    c.desc.rise = std::clamp(desc.rise, -2.0f, 2.0f);
    c.origin = desc.at;
    // (By its size: some 1,500 cells of it at full thickness, half a metre for a room's.)
    c.cell = std::clamp(desc.cell > 0.0f ? desc.cell : std::cbrt(desc.volume / 1500.0f), desc.cell > 0.0f ? k_least_cell : 0.4f, k_most_cell);
    const float cells = desc.volume / (c.cell * c.cell * c.cell);
    const bool lasts = desc.seconds >= static_cast<float>(k_step_seconds);
    if (!std::isfinite(cells) || (lasts && !std::isfinite(cells / desc.seconds))) return 0;
    const u32 first = node_at(c, {});
    if (lasts) {
        c.rate = cells / desc.seconds;
        c.left = desc.seconds;
    } else if (first != k_none) {
        c.nodes[first].density = cells;
    }
    m_clouds.push_back(std::move(c));
    return m_clouds.back().id;
}

SmokeId Smoke::give(const DVec3& at, float volume, u32 kind) {
    if (!good(at) || !(volume > 0.0f) || !std::isfinite(volume)) return 0;
    for (Cloud& c : m_clouds) {
        if (c.desc.kind != kind || c.nodes.size() >= m_settings.max_cells_each) continue;
        const auto it = c.at.find(key_of(c, at));
        if (it == c.at.end()) continue;
        const float more = volume / (c.cell * c.cell * c.cell);
        if (!std::isfinite(more)) return 0;
        c.nodes[it->second].density += more;
        return c.id;
    }
    return 0;
}

bool Smoke::feed(SmokeId id, const DVec3& at, float volume_a_second, float seconds) {
    const auto c = std::find_if(m_clouds.begin(), m_clouds.end(), [id](const Cloud& k) { return k.id == id; });
    if (id == 0 || c == m_clouds.end() || !good(at) || !std::isfinite(volume_a_second) || volume_a_second < 0.0f || !std::isfinite(seconds)) return false;
    const Key source = key_of(*c, at);
    const float rate = volume_a_second / (c->cell * c->cell * c->cell);
    if (std::max({std::abs(source.x), std::abs(source.y), std::abs(source.z)}) > k_most_reach || !std::isfinite(rate)) return false; // (farther than one gets)
    c->source = source;
    c->rate = rate;
    c->left = std::max(seconds, 0.0f);
    return true;
}

void Smoke::clear() {
    m_clouds.clear();
    m_out.clear();
    m_owed = 0.0;
    m_cells = 0;
    m_rays = 0;
}

u32 Smoke::node_at(Cloud& c, const Key& key) {
    if (const auto it = c.at.find(key); it != c.at.end()) return it->second;
    if (m_cells >= m_settings.max_cells || c.nodes.size() >= m_settings.max_cells_each || std::abs(key.x) > k_most_reach || std::abs(key.y) > k_most_reach || std::abs(key.z) > k_most_reach) return k_none;
    const u32 made = static_cast<u32>(c.nodes.size());
    Node n;
    n.key = key;
    n.next.fill(k_none);
    for (u32 s = 0; s < 6; ++s) {
        const auto beside = c.at.find({key.x + k_sides[s][0], key.y + k_sides[s][1], key.z + k_sides[s][2]});
        if (beside == c.at.end()) continue;
        n.next[s] = beside->second;
        Node& o = c.nodes[beside->second];
        o.next[s ^ 1u] = made;
        n.way[s] = o.way[s ^ 1u];
    }
    c.nodes.push_back(n);
    c.at.emplace(key, made);
    ++m_cells;
    return made;
}

void Smoke::look(Cloud& c, u32 node, u32 side, const PhysicsWorld& physics) {
    const DVec3 from = place(c, c.nodes[node].key);
    const Vec3 way{static_cast<float>(k_sides[side][0]), static_cast<float>(k_sides[side][1]), static_cast<float>(k_sides[side][2])};
    ++m_rays;
    const Way found = physics.raycast(from, way, c.cell) ? Way::shut : Way::open;
    c.nodes[node].way[side] = found;
    c.nodes[node].stale &= static_cast<u8>(~(1u << side));
    if (const u32 o = c.nodes[node].next[side]; o != k_none) {
        c.nodes[o].way[side ^ 1u] = found;
        c.nodes[o].stale &= static_cast<u8>(~(1u << (side ^ 1u)));
    }
}

void Smoke::changed(const DVec3& at, double radius) {
    if (!good(at) || !(radius >= 0.0)) return;
    for (Cloud& c : m_clouds) {
        const double reach = radius + 1.8 * static_cast<double>(c.cell);
        for (Node& n : c.nodes) {
            const DVec3 d = place(c, n.key) - at;
            if (d.x * d.x + d.y * d.y + d.z * d.z > reach * reach) continue;
            n.stale = 0x3Fu;
            for (u32 s = 0; s < 6; ++s) {
                if (n.next[s] != k_none) c.nodes[n.next[s]].stale |= static_cast<u8>(1u << (s ^ 1u));
            }
            n.looked_up = false;
        }
    }
}

void Smoke::spread(Cloud& c, const PhysicsWorld& physics, const Vec3& wind, float seconds, float share) {
    // (Cells made in this pass fill in it, and go on in the next.)
    const usize count = c.nodes.size();
    m_flow.assign(c.nodes.size(), 0.0f);
    const float hot = std::clamp(k_rise * c.desc.rise * seconds / c.cell, -0.3f, 0.3f);
    // (From another of them each time: with fewer rays than they want, not the same ones first always.)
    const usize first = count > 0 ? (static_cast<usize>(m_tick / k_ticks) * 389u) % count : 0;
    for (usize turn = 0; turn < count; ++turn) {
        const usize i = (first + turn) % count;
        const float own = c.nodes[i].density;
        if (own <= 0.0f) continue;
        std::array<float, 6> goes{};
        std::array<u32, 6> to{};
        float all = 0.0f;
        for (u32 s = 0; s < 6; ++s) {
            u32 o = c.nodes[i].next[s];
            // (Thin smoke stays, but what the wind takes goes on.)
            const float blown = c.nodes[i].sky ? wind.x * static_cast<float>(k_sides[s][0]) + wind.z * static_cast<float>(k_sides[s][2]) : 0.0f;
            if (o == k_none && own < (blown > 0.0f ? k_least : k_edge)) continue;
            const float there = o != k_none ? c.nodes[o].density : 0.0f;
            // (Pressed thicker than full it goes as fast as it can.)
            float out = std::max(own - there, 0.0f) * (own > k_full ? k_share : share);
            if ((s == 2 && hot > 0.0f) || (s == 3 && hot < 0.0f)) out += own * std::fabs(hot) * std::clamp(1.0f - there / std::max(k_full, own), 0.0f, 1.0f); // (up, till it is full there; dust down)
            if (blown > 0.0f) out += own * std::min(blown * seconds / c.cell, 0.8f);
            if (!(out > 1.0e-6f)) continue;
            if (c.nodes[i].way[s] == Way::unknown || (static_cast<u32>(c.nodes[i].stale) >> s & 1u) != 0) {
                if (m_rays < m_settings.rays_per_tick) look(c, static_cast<u32>(i), s, physics);
                else if (c.nodes[i].way[s] == Way::unknown) continue; // (its next step)
            }
            if (c.nodes[i].way[s] != Way::open) continue;
            if (o == k_none) {
                const Key k = c.nodes[i].key;
                o = node_at(c, {k.x + k_sides[s][0], k.y + k_sides[s][1], k.z + k_sides[s][2]});
                if (o == k_none) continue;
                c.nodes[o].sky = c.nodes[i].sky; // (as where it comes from, till it is looked at)
                m_flow.resize(c.nodes.size(), 0.0f);
            }
            goes[s] = out;
            to[s] = o;
            all += out;
        }
        if (!(all > 0.0f)) continue;
        const float part = std::min(1.0f, k_most_moved * own / all); // (no more than it has)
        for (u32 s = 0; s < 6; ++s) {
            if (goes[s] > 0.0f) m_flow[to[s]] += goes[s] * part;
        }
        m_flow[i] -= all * part;
    }
    for (usize i = 0; i < c.nodes.size(); ++i) c.nodes[i].density = std::max(c.nodes[i].density + m_flow[i], 0.0f);
}

void Smoke::trim(Cloud& c, const Vec3& wind) {
    // (Thin ones with nothing thick beside them go, and what is in them to the thickest open one beside that
    // stays: thinned at its rim a cloud draws in, it is not lost. Its source stays while more is to come.)
    const auto stays = [&](const Node& n) {
        if (n.density >= k_least || (c.left > 0.0f && n.key == c.source)) return true;
        for (u32 s = 0; s < 6 && n.density > 0.0f; ++s) {
            if (n.next[s] != k_none && c.nodes[n.next[s]].density >= k_edge) return true;
        }
        return false;
    };
    std::vector<u8> stay(c.nodes.size(), 0);
    for (usize i = 0; i < c.nodes.size(); ++i) stay[i] = stays(c.nodes[i]) ? 1 : 0;
    for (usize i = 0; i < c.nodes.size(); ++i) {
        const Node& n = c.nodes[i];
        if (stay[i] != 0 || !(n.density > 0.0f)) continue;
        u32 best = k_none;
        float most = 0.0f;
        for (u32 s = 0; s < 6; ++s) {
            const u32 o = n.next[s];
            if (o == k_none || stay[o] != 1 || n.way[s] != Way::open) continue;
            // (Outside, on down the wind sooner than back: the tail catches up.)
            const bool on = n.sky && wind.x * static_cast<float>(k_sides[s][0]) + wind.z * static_cast<float>(k_sides[s][2]) > 0.0f;
            if (const float good = c.nodes[o].density + (on ? 100.0f : 0.0f); best == k_none || good > most) {
                best = o;
                most = good;
            }
        }
        if (best != k_none) c.nodes[best].density += n.density;
        else if (n.density >= 0.1f * k_least) stay[i] = 2; // (alone: kept as it is)
    }
    std::vector<u32> to(c.nodes.size(), k_none);
    std::vector<Node> kept;
    kept.reserve(c.nodes.size());
    for (usize i = 0; i < c.nodes.size(); ++i) {
        if (stay[i] == 0) continue;
        to[i] = static_cast<u32>(kept.size());
        kept.push_back(c.nodes[i]);
    }
    if (kept.size() == c.nodes.size()) return;
    m_cells -= static_cast<u32>(c.nodes.size() - kept.size());
    for (const Node& n : c.nodes) {
        if (to[c.at.at(n.key)] == k_none) c.at.erase(n.key);
    }
    for (Node& n : kept) {
        c.at[n.key] = to[c.at.at(n.key)];
        for (u32 s = 0; s < 6; ++s) {
            if (n.next[s] != k_none) n.next[s] = to[n.next[s]];
        }
    }
    c.nodes = std::move(kept);
}

void Smoke::coarsen(Cloud& c) {
    // As wide as one gets, and most of it in the open, where no wall needs the finer cells: eight in one, and it goes on.
    const usize count = c.nodes.size();
    if (2.0f * c.cell > k_most_cell || !(count * 20 >= static_cast<usize>(m_settings.max_cells_each) * 19 || (m_cells >= m_settings.max_cells && count > 1024))) return;
    float all = 0.0f, open = 0.0f;
    for (const Node& n : c.nodes) {
        all += n.density;
        open += n.sky ? n.density : 0.0f;
    }
    if (open < 0.7f * all) return;
    const auto half = [](i32 v) { return v >= 0 ? v / 2 : (v - 1) / 2; };
    std::vector<Node> fine;
    std::swap(fine, c.nodes);
    c.at.clear();
    m_cells -= static_cast<u32>(count);
    const double shift = 0.5 * static_cast<double>(c.cell);
    c.origin = c.origin + DVec3{shift, shift, shift};
    c.cell *= 2.0f;
    c.rate *= 0.125f;
    c.source = {half(c.source.x), half(c.source.y), half(c.source.z)};
    c.lo = {half(c.lo.x), half(c.lo.y), half(c.lo.z)};
    c.hi = {half(c.hi.x), half(c.hi.y), half(c.hi.z)};
    c.turn = 0;
    for (const Node& n : fine) {
        const u32 to = node_at(c, {half(n.key.x), half(n.key.y), half(n.key.z)});
        if (to == k_none) continue; // (there is room: there were more)
        c.nodes[to].density += 0.125f * n.density;
        c.nodes[to].sky = c.nodes[to].sky || n.sky;
    }
}

void Smoke::step(const PhysicsWorld& physics, const Vec3& wind) {
    constexpr float dt = static_cast<float>(k_step_seconds);
    ++m_tick;
    m_rays = 0;
    const auto turn = [this](const Cloud& c) { return c.id % k_ticks == m_tick % k_ticks; };
    for (Cloud& c : m_clouds) {
        if (!turn(c)) continue;
        if (c.left > 0.0f) {
            u32 n = node_at(c, c.source);
            if (n == k_none && !c.nodes.empty()) { // (no more cells: into the nearest there is)
                const auto off = [&c](const Node& a) {
                    const double x = a.key.x - c.source.x, y = a.key.y - c.source.y, z = a.key.z - c.source.z;
                    return x * x + y * y + z * z;
                };
                n = static_cast<u32>(std::min_element(c.nodes.begin(), c.nodes.end(), [&](const Node& a, const Node& b) { return off(a) < off(b); }) - c.nodes.begin());
            }
            if (n != k_none) c.nodes[n].density += c.rate * std::min(dt, c.left);
            c.left = std::max(c.left - dt, 0.0f);
        }
        // (Whether the sky is over where it begins: the wind has it from the first.)
        if (!c.nodes.empty() && !c.nodes.front().looked_up) {
            PhysicsWorld::RayFilter roof;
            roof.fixed_only = true;
            ++m_rays;
            c.nodes.front().sky = !physics.raycast(place(c, c.nodes.front().key), {0.0f, 1.0f, 0.0f}, k_sky, roof);
            c.nodes.front().looked_up = true;
        }
        // Pressed thicker than full it goes on as fast as it can: a blast's fills a room in a moment.
        const float mixes = k_mixes * dt / (c.cell * c.cell);
        const u32 passes = std::clamp(static_cast<u32>(std::ceil(mixes / k_share)), 1u, k_most_passes);
        const float each = dt / static_cast<float>(passes);
        for (u32 pass = 0; pass < k_most_passes; ++pass) {
            spread(c, physics, wind, pass < passes ? each : 0.0f, pass < passes ? std::min(mixes / static_cast<float>(passes), k_share) : 0.0f);
            float thickest = 0.0f;
            for (const Node& n : c.nodes) thickest = std::max(thickest, n.density);
            if (pass + 1 >= passes && thickest <= 1.2f * k_full) break;
        }
        PhysicsWorld::RayFilter fixed;
        fixed.fixed_only = true;
        c.lo = c.hi = c.nodes.empty() ? Key{} : c.nodes.front().key;
        for (Node& n : c.nodes) {
            c.lo = {std::min(c.lo.x, n.key.x), std::min(c.lo.y, n.key.y), std::min(c.lo.z, n.key.z)};
            c.hi = {std::max(c.hi.x, n.key.x), std::max(c.hi.y, n.key.y), std::max(c.hi.z, n.key.z)};
            if (!n.looked_up && m_rays < m_settings.rays_per_tick) {
                ++m_rays;
                n.sky = !physics.raycast(place(c, n.key), {0.0f, 1.0f, 0.0f}, k_sky, fixed);
                n.looked_up = true;
            }
            n.density *= std::exp(-dt * (n.sky ? k_open_fades : 1.0f) / c.desc.fades);
        }
        trim(c, wind);
        coarsen(c);
    }
    std::erase_if(m_clouds, [](const Cloud& c) { return c.nodes.empty() && !(c.left > 0.0f); });
    // A few of what was looked at before, round and round: a door opened, a wall gone.
    for (Cloud& c : m_clouds) {
        if (!turn(c)) continue;
        const usize share = std::min<usize>(c.nodes.size(), 1 + c.nodes.size() / 24);
        for (usize k = 0; k < share && m_rays < m_settings.rays_per_tick; ++k) {
            if (c.turn >= c.nodes.size()) c.turn = 0;
            for (u32 s = 0; s < 6; s += 2) look(c, c.turn, s, physics);
            c.nodes[c.turn].looked_up = false;
            ++c.turn;
        }
    }
}

void Smoke::tell() {
    m_out.clear();
    for (const Cloud& c : m_clouds) {
        for (const Node& n : c.nodes) {
            if (n.density >= k_least) m_out.push_back({place(c, n.key), n.density, c.cell, n.sky, c.id, c.desc.kind});
        }
    }
}

void Smoke::update(double seconds, const PhysicsWorld& physics, const Vec3& wind, u32 most_ticks) {
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return;
    if (m_clouds.empty()) {
        m_owed = 0.0;
        m_out.clear();
        return;
    }
    const Vec3 blows = std::isfinite(wind.x) && std::isfinite(wind.z) ? wind : Vec3{};
    bool stepped = false;
    constexpr double tick = k_step_seconds / k_ticks;
    m_owed = std::min(m_owed + seconds, tick * (std::max(most_ticks, 1u) + 0.5));
    while (m_owed + 1.0e-9 >= tick) {
        m_owed -= tick;
        step(physics, blows);
        stepped = true;
    }
    if (stepped) tell();
}

float Smoke::density(const DVec3& at) const {
    float most = 0.0f;
    if (!good(at)) return most;
    for (const Cloud& c : m_clouds) {
        if (const auto it = c.at.find(key_of(c, at)); it != c.at.end()) most = std::max(most, c.nodes[it->second].density);
    }
    return most;
}

float Smoke::between(const DVec3& from, const DVec3& to) const {
    if (m_clouds.empty() || !good(from) || !good(to)) return 0.0f;
    const DVec3 way = to - from;
    const double far = std::sqrt(way.x * way.x + way.y * way.y + way.z * way.z);
    if (!(far > 0.0)) return 0.0f;
    float sum = 0.0f;
    for (const Cloud& c : m_clouds) {
        // (Only what of the line passes through the box it is in.)
        const double size = static_cast<double>(c.cell);
        const DVec3 lo = place(c, c.lo), hi = place(c, c.hi);
        double start = 0.0, end = 1.0;
        const auto slab = [&](double a, double b, double p, double d) {
            a -= 0.5 * size;
            b += 0.5 * size;
            if (std::fabs(d) < 1.0e-9) {
                if (p < a || p > b) end = -1.0;
                return;
            }
            const double u = (a - p) / d, v = (b - p) / d;
            start = std::max(start, std::min(u, v));
            end = std::min(end, std::max(u, v));
        };
        slab(lo.x, hi.x, from.x, way.x);
        slab(lo.y, hi.y, from.y, way.y);
        slab(lo.z, hi.z, from.z, way.z);
        if (!(end > start)) continue;
        const double length = (end - start) * far;
        const u32 n = static_cast<u32>(std::clamp(std::ceil(length / (0.5 * size)), 1.0, 8192.0));
        const double each = length / n;
        for (u32 k = 0; k < n; ++k) {
            const double d = start + (end - start) * (k + 0.5) / n;
            if (const auto it = c.at.find(key_of(c, from + way * d)); it != c.at.end()) {
                sum += std::min(c.nodes[it->second].density, 1.0f) * static_cast<float>(each);
            }
        }
    }
    return sum;
}

Smoke::Stats Smoke::stats() const {
    Stats s;
    s.clouds = static_cast<u32>(m_clouds.size());
    s.cells = m_cells;
    s.rays = m_rays;
    for (const Cloud& c : m_clouds) {
        float sum = 0.0f;
        for (const Node& n : c.nodes) sum += n.density;
        s.amount += sum * c.cell * c.cell * c.cell;
    }
    return s;
}

} // namespace giant::sim
