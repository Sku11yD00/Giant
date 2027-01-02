#include "giant/world/water.h"

#include "giant/world/terrain.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace giant::world {

namespace {

constexpr double k_max_coordinate = k_world_reach; // metres from the origin

bool finite_point(double x, double z) {
    return std::isfinite(x) && std::isfinite(z) && std::fabs(x) <= k_max_coordinate &&
           std::fabs(z) <= k_max_coordinate;
}

bool in_unit(const Vec3& v, float maximum) {
    for (const float c : {v.x, v.y, v.z}) {
        if (!std::isfinite(c) || c < 0.0f || c > maximum) return false;
    }
    return true;
}

bool level_ok(float level) { return std::isfinite(level) && std::fabs(level) <= k_max_terrain_height; }

// Even-odd: inside the shore.
bool inside(std::span<const WaterPoint> shore, double x, double z) {
    bool in = false;
    for (usize i = 0, j = shore.size() - 1; i < shore.size(); j = i++) {
        const WaterPoint& a = shore[i];
        const WaterPoint& b = shore[j];
        if ((a.z > z) != (b.z > z)) {
            const double cross = a.x + (z - a.z) / (b.z - a.z) * (b.x - a.x);
            if (x < cross) in = !in;
        }
    }
    return in;
}

} // namespace

std::string_view water_kind_name(WaterKind kind) {
    switch (kind) {
    case WaterKind::lake: return "lake";
    case WaterKind::river: return "river";
    case WaterKind::sea: return "sea";
    }
    return "lake";
}

std::optional<WaterKind> water_kind_from_name(std::string_view name) {
    if (name == "lake") return WaterKind::lake;
    if (name == "river") return WaterKind::river;
    if (name == "sea") return WaterKind::sea;
    return std::nullopt;
}

std::optional<std::string> check_water(const Water& w) {
    if (w.name.empty() || w.name.size() > 256) return "name must be 1 to 256 bytes";
    if (!level_ok(w.level)) return "level must be a finite height within the terrain's range";
    if (!std::isfinite(w.flow) || w.flow < 0.0f || w.flow > 20.0f) return "flow must be from 0 to 20 metres a second";
    if (!in_unit(w.color, 1.0f)) return "color values must be from 0 to 1";
    if (!in_unit(w.absorption, 10.0f)) return "absorption values must be from 0 to 10 a metre";
    if (!std::isfinite(w.turbidity) || w.turbidity < 0.0f || w.turbidity > 1.0f) return "turbidity must be from 0 to 1";
    if (!std::isfinite(w.waves) || w.waves < 0.0f || w.waves > 4.0f) return "waves must be from 0 to 4";
    if (!std::isfinite(w.litter) || w.litter < 0.0f || w.litter > 1.0f) return "litter must be from 0 to 1";
    if (!std::isfinite(w.lilies) || w.lilies < 0.0f || w.lilies > 1.0f) return "lilies must be from 0 to 1";
    if (!std::isfinite(w.plankton) || w.plankton < 0.0f || w.plankton > 1.0f) return "plankton must be from 0 to 1";
    if (!std::isfinite(w.tide) || w.tide < 0.0f || w.tide > k_most_tide) return "tide must be from 0 to 20 metres";
    if (!std::isfinite(w.fish) || w.fish < 0.0f || w.fish > 1.0f) return "fish must be from 0 to 1";
    if (!std::isfinite(w.bed_depth) || w.bed_depth < 0.0f || w.bed_depth > k_most_water_bed) return "bed_depth must be from 0 to 50 metres";
    if (w.outline.size() > k_max_water_points || w.path.size() > k_max_water_points) {
        return "at most " + std::to_string(k_max_water_points) + " points";
    }
    for (const WaterPoint& p : w.outline) {
        if (!finite_point(p.x, p.z)) return "outline points must be finite and within 100,000 km";
    }
    for (const RiverPoint& p : w.path) {
        if (!finite_point(p.x, p.z)) return "path points must be finite and within 100,000 km";
        if (!std::isfinite(p.width) || p.width < 0.5f || p.width > 2000.0f) return "path widths must be from 0.5 to 2000 metres";
        if (!level_ok(p.level)) return "path levels must be finite heights within the terrain's range";
    }
    switch (w.kind) {
    case WaterKind::lake:
        if (w.outline.size() < 3) return "a lake needs an outline of 3 or more points";
        if (!w.path.empty()) return "a lake has no path";
        break;
    case WaterKind::river:
        if (w.path.size() < 2) return "a river needs a path of 2 or more points";
        if (!w.outline.empty()) return "a river has no outline";
        for (usize i = 1; i < w.path.size(); ++i) {
            if (w.path[i].x == w.path[i - 1].x && w.path[i].z == w.path[i - 1].z) return "path points must differ from the one before";
        }
        break;
    case WaterKind::sea:
        if (w.giants.size() > k_max_giant_waves) return "a sea has at most 4 giant waves";
        for (const GiantWave& g : w.giants) {
            if (const auto bad = check_giant_wave(g)) return bad;
            if (std::count_if(w.giants.begin(), w.giants.end(), [&g](const GiantWave& o) { return o.name == g.name; }) > 1) return "two giant waves have the same name";
        }
        if (!w.outline.empty() || !w.path.empty()) return "the sea has no outline or path";
        break;
    }
    return std::nullopt;
}

std::optional<std::string> check_lake_shore(const Water& w) {
    if (w.kind != WaterKind::lake) return std::nullopt;
    std::vector<WaterPoint> points;
    points.reserve(w.outline.size());
    for (const WaterPoint& p : w.outline) {
        if (points.empty() || !(p == points.back())) points.push_back(p);
    }
    while (points.size() > 1 && points.back() == points.front()) points.pop_back();
    if (points.size() < 3) return "a lake's outline needs 3 or more different points";
    const WaterPoint& o = points[0];
    double area = 0.0;
    for (usize i = 0; i < points.size(); ++i) {
        const WaterPoint& a = points[i];
        const WaterPoint& b = points[(i + 1) % points.size()];
        area += (a.x - o.x) * (b.z - o.z) - (b.x - o.x) * (a.z - o.z);
    }
    if (!(std::fabs(area) > 0.0) || !std::isfinite(area)) return "a lake's outline has no area (its points lie in a line)";
    if (shore_crosses_itself(points)) return "a lake's outline crosses or touches itself";
    return std::nullopt;
}

bool water_bounds(const Water& w, double& min_x, double& min_z, double& max_x, double& max_z) {
    if (w.kind == WaterKind::sea) return false;
    min_x = min_z = std::numeric_limits<double>::infinity();
    max_x = max_z = -std::numeric_limits<double>::infinity();
    for (const WaterPoint& p : w.outline) {
        min_x = std::min(min_x, p.x);
        max_x = std::max(max_x, p.x);
        min_z = std::min(min_z, p.z);
        max_z = std::max(max_z, p.z);
    }
    for (const RiverPoint& p : w.path) {
        const double r = p.width * 0.5;
        min_x = std::min(min_x, p.x - r);
        max_x = std::max(max_x, p.x + r);
        min_z = std::min(min_z, p.z - r);
        max_z = std::max(max_z, p.z + r);
    }
    return min_x <= max_x;
}

double shore_turn(const WaterPoint& o, const WaterPoint& a, const WaterPoint& b, const WaterPoint& c) {
    const double ax = a.x - o.x, az = a.z - o.z;
    const double bx = b.x - o.x, bz = b.z - o.z;
    const double cx = c.x - o.x, cz = c.z - o.z;
    return (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
}

bool shore_crosses_itself(std::span<const WaterPoint> p) {
    const usize n = p.size();
    if (n < 3) return false;
    const WaterPoint& o = p[0];
    double area = 0.0;
    for (usize i = 0; i < n; ++i) {
        const WaterPoint& a = p[i];
        const WaterPoint& b = p[(i + 1) % n];
        area += (a.x - o.x) * (b.z - o.z) - (b.x - o.x) * (a.z - o.z);
    }
    const double straight = std::fabs(area) * 1e-12;
    // A sweep along x: edges sorted by their least x, each against those
    // starting before it ends.
    std::vector<u32> order(n);
    std::iota(order.begin(), order.end(), 0u);
    const auto lo = [&](u32 e) { return std::min(p[e].x, p[(e + 1) % n].x); };
    const auto hi = [&](u32 e) { return std::max(p[e].x, p[(e + 1) % n].x); };
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return lo(a) < lo(b); });
    const auto side = [&](const WaterPoint& a, const WaterPoint& b, const WaterPoint& c) {
        const double s = shore_turn(o, a, b, c);
        return s > straight ? 1 : (s < -straight ? -1 : 0);
    };
    const auto on = [&](const WaterPoint& a, const WaterPoint& b, const WaterPoint& c) {
        // c on the segment a-b (already known in line with it).
        return std::min(a.x, b.x) <= c.x && c.x <= std::max(a.x, b.x) && std::min(a.z, b.z) <= c.z &&
               c.z <= std::max(a.z, b.z);
    };
    for (usize i = 0; i < n; ++i) {
        const u32 e = order[i];
        const WaterPoint& a = p[e];
        const WaterPoint& b = p[(e + 1) % n];
        const double end = hi(e);
        for (usize j = i + 1; j < n && lo(order[j]) <= end; ++j) {
            const u32 f = order[j];
            if (f == (e + 1) % n || e == (f + 1) % n) continue; // neighbours share a point
            const WaterPoint& c = p[f];
            const WaterPoint& d = p[(f + 1) % n];
            if (std::max(c.z, d.z) < std::min(a.z, b.z) || std::max(a.z, b.z) < std::min(c.z, d.z)) continue;
            const int s1 = side(a, b, c), s2 = side(a, b, d), s3 = side(c, d, a), s4 = side(c, d, b);
            if (s1 * s2 < 0 && s3 * s4 < 0) return true;
            if ((s1 == 0 && on(a, b, c)) || (s2 == 0 && on(a, b, d)) || (s3 == 0 && on(c, d, a)) ||
                (s4 == 0 && on(c, d, b))) {
                return true;
            }
        }
    }
    return false;
}

void lake_row(const Water& lake, double z, std::vector<double>& out) {
    out.clear();
    if (!lake.visible || lake.kind != WaterKind::lake || lake.outline.size() < 3) return;
    // (inside()'s crossings, each by the same sum: the same answer as its own.)
    const std::span<const WaterPoint> shore = lake.outline;
    for (usize i = 0, j = shore.size() - 1; i < shore.size(); j = i++) {
        const WaterPoint& a = shore[i];
        const WaterPoint& b = shore[j];
        if ((a.z > z) != (b.z > z)) out.push_back(a.x + (z - a.z) / (b.z - a.z) * (b.x - a.x));
    }
    std::sort(out.begin(), out.end());
}

std::optional<WaterHere> water_part_at(const Water& w, usize segment, double x, double z, double& nearness) {
    nearness = 0.0;
    if (!w.visible) return std::nullopt;
    if (w.kind == WaterKind::sea) return WaterHere{&w, w.level};
    if (w.kind == WaterKind::lake) {
        if (w.outline.size() >= 3 && inside(w.outline, x, z)) return WaterHere{&w, w.level};
        return std::nullopt;
    }
    // A river's stretch: measured against its half width there (so a wide
    // stretch beside a narrow one is found where it reaches).
    if (segment + 1 >= w.path.size()) return std::nullopt;
    const RiverPoint& a = w.path[segment];
    const RiverPoint& b = w.path[segment + 1];
    const double dx = b.x - a.x, dz = b.z - a.z;
    const double len2 = dx * dx + dz * dz;
    if (!(len2 > 0.0)) return std::nullopt;
    const double along = ((x - a.x) * dx + (z - a.z) * dz) / len2;
    // A river's ends are cut square across, as it is drawn (src/water_meshes.cpp): no water past them.
    if ((segment == 0 && along < 0.0) || (segment + 2 == w.path.size() && along > 1.0)) return std::nullopt;
    // Past a point inside the river: the stretch beyond it has it where it runs on past the point
    // (at its own width: where the width changes there, not this stretch's rounded past it); this
    // one only in the wedge outside a bend that neither reaches straight across.
    const auto past = [&](usize from, usize to) {
        const RiverPoint& c = w.path[from];
        const RiverPoint& e = w.path[to];
        const double ex = e.x - c.x, ez = e.z - c.z;
        return (x - c.x) * ex + (z - c.z) * ez >= 0.0 && ex * ex + ez * ez > 0.0;
    };
    if (along > 1.0 && past(segment + 1, segment + 2)) return std::nullopt;
    if (along < 0.0 && past(segment, segment - 1)) return std::nullopt;
    const double t = std::clamp(along, 0.0, 1.0);
    const double px = a.x + dx * t - x, pz = a.z + dz * t - z;
    const double half = 0.5 * (a.width + (b.width - a.width) * t);
    if (!(half > 0.0)) return std::nullopt; // (unchecked data: no width, no water)
    const double d = std::sqrt(px * px + pz * pz) / half;
    if (!(d <= 1.0)) return std::nullopt;
    nearness = d;
    const double len = std::sqrt(len2);
    WaterHere here;
    here.water = &w;
    here.level = static_cast<float>(a.level + (b.level - a.level) * t);
    here.flow_x = static_cast<float>(dx / len * w.flow);
    here.flow_z = static_cast<float>(dz / len * w.flow);
    here.width = static_cast<float>(2.0 * half);
    return here;
}

std::optional<WaterHere> water_at(std::span<const Water> waters, double x, double z) {
    std::optional<WaterHere> best;
    for (const Water& w : waters) {
        if (!w.visible) continue;
        double nearness = 0.0;
        std::optional<WaterHere> here;
        if (w.kind == WaterKind::sea) {
            here = water_part_at(w, 0, x, z, nearness);
        } else {
            double x0, z0, x1, z1;
            if (!water_bounds(w, x0, z0, x1, z1) || x < x0 || x > x1 || z < z0 || z > z1) continue;
            if (w.kind == WaterKind::lake) {
                here = water_part_at(w, 0, x, z, nearness);
            } else {
                // The nearest stretch whose half width reaches the point.
                double nearest = std::numeric_limits<double>::infinity();
                for (usize i = 0; i + 1 < w.path.size(); ++i) {
                    const std::optional<WaterHere> h = water_part_at(w, i, x, z, nearness);
                    if (h && nearness < nearest) {
                        nearest = nearness;
                        here = h;
                    }
                }
            }
        }
        if (here && (!best || here->level > best->level)) best = here;
    }
    return best;
}

Swell sea_swell(const Vec3& velocity) {
    double wx = std::isfinite(velocity.x) ? velocity.x : 0.0;
    double wz = std::isfinite(velocity.z) ? velocity.z : 0.0;
    double speed = std::sqrt(wx * wx + wz * wz);
    if (!(speed > 1e-3)) {
        wx = 1.0;
        wz = 0.0;
        speed = 0.0;
    }
    speed = std::min(speed, 40.0);
    const double angle = std::atan2(wz, wx);
    constexpr double two_pi = 6.283185307179586;
    // The sea this wind grows (Pierson-Moskowitz): its peak's length and its
    // significant height (four times the surface's standard deviation).
    const double longest = std::clamp(two_pi * speed * speed / (0.877 * 0.877 * k_swell_gravity), 40.0, 250.0);
    const double significant = std::clamp(0.21 * speed * speed / k_swell_gravity, 0.3, 4.0);
    // Three waves running with the wind, one from far off (a calm's swell).
    static constexpr double k_lengths[k_swell_set] = {1.0, 0.73, 0.57, 1.4};
    static constexpr double k_turns[k_swell_set] = {0.0, 0.5, -0.42, 2.1};
    static constexpr double k_shares[k_swell_set] = {0.62, 0.42, 0.33, 0.25};
    static constexpr double k_phases[k_swell_set] = {0.0, 2.1, 4.4, 1.3};
    // Shares scaled so their variance (half the amplitudes squared, summed)
    // is the significant height's (a quarter of it, squared).
    double variance = 0.0;
    for (const double s : k_shares) variance += 0.5 * s * s;
    const double scale = significant / 4.0 / std::sqrt(variance);
    Swell out;
    for (u32 i = 0; i < k_swell_set; ++i) {
        const double length = longest * k_lengths[i];
        const double k = two_pi / length;
        SwellWave& w = out.waves[i];
        w.dir_x = static_cast<float>(std::cos(angle + k_turns[i]));
        w.dir_z = static_cast<float>(std::sin(angle + k_turns[i]));
        w.k = static_cast<float>(k);
        // No steeper than a wave keeps its shape (k a 0.12).
        w.amplitude = static_cast<float>(std::min(k_shares[i] * scale, 0.12 / k));
        w.phase = static_cast<float>(k_phases[i]);
    }
    return out;
}

namespace {

// A wave that is there (as the renderer's water_swell keeps them).
bool wave_there(const SwellWave& w) {
    return std::isfinite(w.dir_x) && std::isfinite(w.dir_z) && std::isfinite(w.k) && std::isfinite(w.amplitude) &&
           std::isfinite(w.phase) && w.k > 0.0f && w.amplitude > 0.0f &&
           static_cast<double>(w.dir_x) * w.dir_x + static_cast<double>(w.dir_z) * w.dir_z > 1e-12;
}

} // namespace

void SwellTrack::update(const Vec3& velocity, double seconds, float sea_ice) {
    const double t = std::isfinite(seconds) ? seconds : 0.0;
    Swell wanted = sea_swell(velocity);
    const float left = 1.0f - 0.95f * (std::isfinite(sea_ice) ? std::clamp(sea_ice, 0.0f, 1.0f) : 0.0f);
    for (SwellWave& w : wanted.waves) w.amplitude *= left;
    const auto wanted_set = [&] {
        std::array<SwellWave, k_swell_set> set{};
        for (u32 i = 0; i < k_swell_set; ++i) set[i] = wanted.waves[i];
        return set;
    };
    // Heights ease towards the wind's (a sudden change of wind: no sudden swell).
    const double dt = m_started ? std::clamp(t - m_last_seconds, 0.0, 1.0e6) : 0.0;
    m_last_seconds = t;
    const float ease = static_cast<float>(1.0 - std::exp(-dt / k_swell_ease));
    const auto follow = [&] {
        for (u32 i = 0; i < k_swell_set; ++i) m_now[i].amplitude += (wanted.waves[i].amplitude - m_now[i].amplitude) * ease;
    };
    double fade = 1.0;
    if (!m_started) {
        m_started = true;
        m_now = wanted_set();
    } else if (m_fading) {
        fade = (t - m_fade_start) / k_swell_fade;
        if (!(fade >= 0.0 && fade < 1.0)) {
            m_fading = false; // (done, or the clock went back)
            fade = 1.0;
        }
    }
    if (!m_fading) {
        // Near enough the wind's: kept, its height following; else a new set fades in.
        const SwellWave& held = m_now[0];
        const SwellWave& want = wanted.waves[0];
        const double turn = static_cast<double>(held.dir_x) * want.dir_x + static_cast<double>(held.dir_z) * want.dir_z;
        const bool near = std::fabs(static_cast<double>(held.k) / static_cast<double>(want.k) - 1.0) <= 0.1 &&
                          turn >= std::cos(15.0 * 3.141592653589793 / 180.0);
        if (near) {
            follow();
        } else {
            m_old = m_now;
            m_now = wanted_set();
            m_fading = true;
            m_fade_start = t;
            fade = 0.0;
        }
    } else {
        // Fading: the new set's heights follow the wind meanwhile.
        follow();
    }
    // Smoothly (an S): the new in, the old out.
    const float in = static_cast<float>(fade * fade * (3.0 - 2.0 * fade));
    for (u32 i = 0; i < k_swell_set; ++i) {
        m_swell.waves[i] = m_now[i];
        m_swell.waves[i].amplitude *= in;
        m_swell.waves[k_swell_set + i] = m_old[i];
        m_swell.waves[k_swell_set + i].amplitude = m_fading ? m_old[i].amplitude * (1.0f - in) : 0.0f;
    }
}

SwellHere swell_at(const Swell& swell, double x, double z, double seconds) {
    SwellHere out;
    if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(seconds)) return out;
    for (const SwellWave& w : swell.waves) {
        if (!wave_there(w)) continue;
        const double k = w.k;
        const double theta = k * (static_cast<double>(w.dir_x) * x + static_cast<double>(w.dir_z) * z) -
                             std::sqrt(k_swell_gravity * k) * seconds + static_cast<double>(w.phase);
        const double a = w.amplitude;
        out.height += a * std::sin(theta);
        const double rise = a * k * std::cos(theta);
        out.slope_x += rise * static_cast<double>(w.dir_x);
        out.slope_z += rise * static_cast<double>(w.dir_z);
    }
    return out;
}

double swell_height(const Swell& swell, double x, double z, double seconds) {
    return swell_at(swell, x, z, seconds).height;
}

float swell_most(const Swell& swell) {
    float most = 0.0f;
    for (const SwellWave& w : swell.waves) {
        if (wave_there(w)) most += w.amplitude;
    }
    return most;
}

float swell_scale(const Water& water) {
    return std::isfinite(water.waves) ? std::clamp(water.waves, 0.0f, 4.0f) : 0.0f;
}

float shoal_share(float depth, float scale) {
    const float s = depth / (2.5f * std::max(scale, 0.25f)); // (water.slang's k_shoal_depth, k_shoal_rise)
    if (!(s > 0.0f)) return 0.0f;
    if (s >= 1.0f) return 1.0f;
    return s * s * (3.0f - 2.0f * s) * (1.0f + 0.3f * 4.0f * s * (1.0f - s) * (1.0f - s));
}

bool tidal_river(const Water& river, const Water& sea, std::span<const Water> all) {
    if (!(river.kind == WaterKind::river && sea.kind == WaterKind::sea && river.visible && sea.visible && sea.tide > 0.0f &&
          river.path.size() >= 2 && river.path.back().level - sea.level <= k_tidal_over)) {
        return false;
    }
    const RiverPoint& end = river.path.back();
    return std::none_of(all.begin(), all.end(), [&end](const Water& l) {
        double x0, z0, x1, z1, nearness = 0.0;
        return l.kind == WaterKind::lake && l.visible && std::fabs(l.level - end.level) <= k_tidal_over && water_bounds(l, x0, z0, x1, z1) &&
               end.x >= x0 && end.x <= x1 && end.z >= z0 && end.z <= z1 && water_part_at(l, 0, end.x, end.z, nearness).has_value();
    });
}

bool same_but_giants(const Water& a, const Water& b) {
    if (a.giants == b.giants) return a == b;
    if (a.name != b.name || a.kind != b.kind) return false;
    Water c = a, d = b;
    c.giants.clear();
    d.giants.clear();
    return c == d;
}

double tidal_level(double level, double sea_level, double tide) {
    if (!std::isfinite(tide) || !std::isfinite(level) || tide == 0.0) return level;
    if (tide > 0.0) return std::max(level, sea_level + tide);
    // (All of it at the sea's own level, none from four times as high over it: it never slopes back up.)
    const double t = std::clamp((level - sea_level) / std::max(-4.0 * tide, 0.5), 0.0, 1.0);
    return level + tide * (1.0 - t * t * (3.0 - 2.0 * t));
}

float high_water(const Water& water) {
    return water.kind == WaterKind::sea && std::isfinite(water.tide) ? water.level + 0.5f * std::clamp(water.tide, 0.0f, k_most_tide) : water.level;
}

namespace {

double eased(double from, double to, double v) {
    const double t = std::clamp((v - from) / (to - from), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double giant_length(const GiantWave& w) {
    const double height = static_cast<double>(w.height);
    return std::max(w.length > 0.0f ? static_cast<double>(w.length) : 10.0 * height, 4.0 * height);
}

} // namespace

std::optional<std::string> check_giant_wave(const GiantWave& w) {
    const auto within = [](float v, float least, float most) { return std::isfinite(v) && v >= least && v <= most; };
    if (w.name.empty() || w.name.size() > 256) return "a giant wave's name must be 1 to 256 bytes";
    if (!finite_point(w.x, w.z)) return "a giant wave's place must be finite and within 100,000 km";
    if (!within(w.yaw, -360.0f, 360.0f)) return "a giant wave's yaw must be from -360 to 360 degrees";
    if (!within(w.height, 1.0f, 60.0f)) return "a giant wave's height must be from 1 to 60 metres";
    if (!within(w.length, 0.0f, 2000.0f)) return "a giant wave's length must be from 0 to 2000 metres";
    if (!within(w.width, 20.0f, 5000.0f)) return "a giant wave's width must be from 20 to 5000 metres";
    if (!within(w.run, 50.0f, 5000.0f)) return "a giant wave's run must be from 50 to 5000 metres";
    if (!within(w.every, 5.0f, 3600.0f)) return "a giant wave must come every 5 to 3600 seconds";
    if (!std::isfinite(w.start) || w.start < 0.0 || w.start > 86400.0) return "a giant wave's start must be from 0 to 86400 seconds";
    return std::nullopt;
}

double giant_wave_takes(const GiantWave& w) {
    if (check_giant_wave(w)) return 0.0;
    return 2.0 * static_cast<double>(w.run) / std::sqrt(k_swell_gravity * giant_length(w) / 6.283185307179586);
}

GiantWaveNow giant_wave_now(const GiantWave& w, double seconds) {
    GiantWaveNow now;
    if (!w.visible || !std::isfinite(seconds) || check_giant_wave(w)) return now;
    const double takes = giant_wave_takes(w), every = std::max(static_cast<double>(w.every), takes);
    double t = std::fmod(seconds - w.start, every);
    if (t < 0.0) t += every;
    if (t >= takes) return now;
    const double yaw = static_cast<double>(w.yaw) * 0.017453292519943295, run = static_cast<double>(w.run);
    const double dx = -std::sin(yaw), dz = -std::cos(yaw), speed = 2.0 * run / takes;
    now.progress = static_cast<float>(2.0 * t / takes - 1.0);
    const double along = run * static_cast<double>(now.progress);
    now.x = w.x + dx * along;
    now.z = w.z + dz * along;
    now.dir_x = static_cast<float>(dx);
    now.dir_z = static_cast<float>(dz);
    now.height = w.height;
    now.length = static_cast<float>(giant_length(w));
    now.half_width = 0.5f * w.width;
    now.speed = static_cast<float>(speed);
    now.seconds = static_cast<float>(t);
    now.falls = static_cast<float>(std::min(speed * std::sqrt(1.8 * static_cast<double>(w.height) / k_swell_gravity) / run, 0.4));
    return now;
}

GiantHere giant_wave_at(const GiantWaveNow& now, double x, double z) {
    GiantHere here;
    if (!(now.height > 0.0f)) return here;
    const double off_x = x - now.x, off_z = z - now.z, dx = static_cast<double>(now.dir_x), dz = static_cast<double>(now.dir_z);
    const double u = (off_x * -dz + off_z * dx) / static_cast<double>(now.half_width), s = off_x * dx + off_z * dz;
    const double length = static_cast<double>(now.length);
    if (!(std::fabs(u) < 1.0) || s > length || s < -length) return here;
    const double side = (1.0 - u * u) * (1.0 - u * u), falls = static_cast<double>(now.falls);
    // (Never the same all along: some of it is ahead, some behind.)
    const double p = static_cast<double>(now.progress) - static_cast<double>(k_giant_peel) * u * u - 0.03 * std::sin(9.0 * u) - 0.015 * std::sin(23.0 * u);
    const double tall = static_cast<double>(now.height) * side * eased(-1.0, -0.2, p) * (1.0 - 0.55 * eased(falls, falls + 0.3, p)) *
                        (1.0 - eased(0.55, 1.0, static_cast<double>(now.progress)));
    if (!(tall > 1e-4)) return here;
    const double front = static_cast<double>(k_giant_front) * length, back = static_cast<double>(k_giant_back) * length;
    const double lean = static_cast<double>(k_giant_lean) * eased(-0.6, 0.0, p) * 1.166 * front * side;
    const auto bell = [&](double at) { const double q = at / (at > 0.0 ? front : back); return std::exp(-q * q); };
    // (Where the water that stands here now came from: its crest is pushed on.)
    double low = s - lean, high = s;
    for (int k = 0; k < 24; ++k) {
        const double middle = 0.5 * (low + high);
        (middle + lean * bell(middle) < s ? low : high) = middle;
    }
    const double from = 0.5 * (low + high), wide = from > 0.0 ? front : back, b = bell(from), rise = -2.0 * from / (wide * wide) * b;
    const double drawn = (from - 2.6 * front) / (1.2 * front), trough = static_cast<double>(k_giant_trough) * std::exp(-drawn * drawn);
    here.height = tall * (b - trough);
    here.slope = std::clamp(tall * (rise + 2.0 * drawn / (1.2 * front) * trough) / std::max(1.0 + lean * rise, 0.05), -6.0, 6.0);
    here.broken = eased(0.6 * falls, falls, p) * side;
    here.flow = static_cast<double>(now.speed) * std::min(tall / static_cast<double>(now.height), 1.0) * b * (0.3 + 0.55 * here.broken);
    return here;
}

double water_fetch(const Water& water) {
    if (water.kind == WaterKind::sea) return std::numeric_limits<double>::infinity();
    if (water.kind == WaterKind::river) {
        double sum = 0.0;
        usize n = 0;
        for (const RiverPoint& p : water.path) {
            if (!std::isfinite(p.width)) continue;
            sum += std::max(static_cast<double>(p.width), 0.0);
            ++n;
        }
        return n == 0 ? 0.0 : 2.0 * sum / static_cast<double>(n);
    }
    const usize n = water.outline.size();
    if (n < 3) return 0.0;
    double twice_area = 0.0;
    double length = 0.0;
    for (usize i = 0; i < n; ++i) {
        const WaterPoint& a = water.outline[i];
        const WaterPoint& b = water.outline[(i + 1) % n];
        twice_area += a.x * b.z - b.x * a.z;
        length += std::hypot(b.x - a.x, b.z - a.z);
    }
    const double fetch = length > 0.0 ? 2.0 * std::abs(twice_area) / length : 0.0;
    return std::isfinite(fetch) ? fetch : 0.0;
}

float surf_share(const Water& water) {
    const double fetch = water_fetch(water);
    if (!(fetch > k_surf_fetch_least)) return 0.0f; // (NaN too)
    const double least = std::sqrt(k_surf_fetch_least);
    const double share = (std::sqrt(fetch) - least) / (std::sqrt(k_surf_fetch_full) - least);
    return static_cast<float>(std::clamp(share, 0.0, 1.0));
}

} // namespace giant::world

namespace giant::world {

namespace {

constexpr double k_gravity = 9.81;

double smooth(double a, double b, double x) {
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// The current's frame round it: along the current (unit) and across it
// (to the left), its speed, and whether it is there at all.
struct CurrentFrame {
    double ex = 1.0, ez = 0.0; // along
    double speed = 0.0;
    double radius = 0.0;
    bool good = false;
};
CurrentFrame frame_of(const WaterObstacle& o) {
    CurrentFrame f;
    const double fx = o.flow_x, fz = o.flow_z;
    if (!std::isfinite(o.x) || !std::isfinite(o.z) || !std::isfinite(fx) || !std::isfinite(fz) ||
        !std::isfinite(o.radius) || !(o.radius > 0.0f) || !std::isfinite(o.covered)) {
        return f;
    }
    f.radius = o.radius;
    f.speed = std::hypot(fx, fz);
    if (f.speed > 1e-6) {
        f.ex = fx / f.speed;
        f.ez = fz / f.speed;
    }
    f.good = true;
    return f;
}

// Its eddies' spacing along the current (metres): carried k_obstacle_carry
// of U, shed St U / D a second: carry D / St (whatever the speed).
double eddy_spacing(double radius) { return k_obstacle_carry * 2.0 * radius / k_obstacle_strouhal; }

// How far behind it (from its middle, along the current) it does anything.
double behind(double radius) { return radius + eddy_spacing(radius) * k_obstacle_eddies + 3.0 * radius; }

} // namespace

double obstacle_phase(const WaterObstacle& o, double seconds) {
    const CurrentFrame f = frame_of(o);
    if (!f.good || !std::isfinite(seconds)) return 0.0;
    const double shed = k_obstacle_strouhal * f.speed / (2.0 * f.radius); // a second, each side
    const double t = seconds * shed;
    if (!std::isfinite(t)) return 0.0;
    return std::clamp(t - std::floor(t), 0.0, 1.0);
}

double obstacle_water(const WaterObstacle& o, double x, double z, double level) {
    const double d = std::hypot(x - o.x, z - o.z);
    const double off = std::fabs(level - static_cast<double>(o.level)) - (k_obstacle_rise + k_obstacle_rise_per * d);
    if (!std::isfinite(off)) return 0.0;
    return std::clamp(1.0 - off / k_obstacle_rise_fade, 0.0, 1.0);
}

void obstacle_bounds(const WaterObstacle& o, double& x0, double& z0, double& x1, double& z1) {
    const CurrentFrame f = frame_of(o);
    x0 = x1 = o.x;
    z0 = z1 = o.z;
    if (!f.good) return;
    const double r = f.radius;
    const double side = k_obstacle_reach * r;
    const double back = f.speed >= k_obstacle_least_speed && o.covered <= 0.0f ? behind(r) : side;
    // The rectangle (-side..back along, -side..side across), turned to the current.
    const double ax = f.ex, az = f.ez, nx = -f.ez, nz = f.ex;
    const double along[2] = {-side, back};
    const double across[2] = {-side, side};
    bool first = true;
    for (double a : along) {
        for (double c : across) {
            const double x = o.x + ax * a + nx * c;
            const double z = o.z + az * a + nz * c;
            x0 = first ? x : std::min(x0, x);
            x1 = first ? x : std::max(x1, x);
            z0 = first ? z : std::min(z0, z);
            z1 = first ? z : std::max(z1, z);
            first = false;
        }
    }
}

ObstacleFlow obstacle_flow(const WaterObstacle& o, double x, double z, double seconds) {
    return obstacle_flow_at_phase(o, x, z, obstacle_phase(o, seconds));
}

ObstacleFlow obstacle_flow_at_phase(const WaterObstacle& o, double x, double z, double phase) {
    ObstacleFlow out;
    const CurrentFrame f = frame_of(o);
    if (!f.good || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(phase)) return out;
    const double r = f.radius;
    const double u0 = f.speed;
    if (!(u0 > 1e-6)) return out; // still water: nothing parts
    const double nx = -f.ez, nz = f.ex;
    const double dx = x - o.x, dz = z - o.z;
    const double px = dx * f.ex + dz * f.ez; // along the current (downstream +)
    const double py = dx * nx + dz * nz;     // across it
    const bool stands = !(o.covered > 0.0f);
    const bool sheds = stands && u0 >= k_obstacle_least_speed;
    const double side = k_obstacle_reach * r;
    const double back = sheds ? behind(r) : side;
    if (px < -side || px > back || std::fabs(py) > side) return out;
    const double r2 = px * px + py * py;
    if (stands && r2 < r * r) {
        // In it (what has no body of its own to keep things out: a scatter
        // rock): pushed out to its rim, and carried on round it as the water there is.
        const double d = std::sqrt(r2);
        const double ox = d > 1e-9 * r ? px / d : -1.0, oy = d > 1e-9 * r ? py / d : 0.0;
        const double rim = 1.001 * r;
        out = obstacle_flow_at_phase(o, o.x + (f.ex * ox + nx * oy) * rim, o.z + (f.ez * ox + nz * oy) * rim, phase);
        const double push = std::max(u0, 0.5) * (1.0 - d / r) + 0.25 * u0;
        out.flow_x += (f.ex * ox + nx * oy) * push;
        out.flow_z += (f.ez * ox + nz * oy) * push;
        return out;
    }
    // A covered one parts it less the deeper its top (none at k_obstacle_covered of its radius).
    const double part = stands ? 1.0 : 0.5 * std::clamp(1.0 - o.covered / (k_obstacle_covered * r), 0.0, 1.0);
    double u = 0.0, v = 0.0, h = 0.0;
    {
        // Potential flow round a cylinder (over a covered one: as if at its rim).
        const double rr2 = std::max(r2, r * r);
        const double k = r * r / (rr2 * rr2);
        const double far = std::clamp((side - std::sqrt(r2)) / (2.0 * r), 0.0, 1.0);
        const double pu = -u0 * k * (px * px - py * py) * part * far;
        const double pv = -u0 * k * 2.0 * px * py * part * far;
        u += pu;
        v += pv;
        // Bernoulli: piled against its nose, dipping at its sides (behind it the wake
        // takes the place of the ideal flow's pile at its tail: no rise there).
        double ph = (u0 * u0 - ((u0 + pu) * (u0 + pu) + pv * pv)) / (2.0 * k_gravity);
        if (px > 0.0 && stands) ph = std::min(ph, 0.0);
        h += ph;
    }
    if (sheds) {
        // The wake: slower behind it (back up against it near), as wide as it, widening.
        const double travel = std::max(px - r, 0.0);
        const double sigma = 0.6 * r + 0.08 * travel;
        const double spacing = eddy_spacing(r);
        const double depth = 0.45 * (0.6 * r / sigma) * std::exp(-travel / (3.0 * spacing)) *
                             std::clamp((back - px) / (2.0 * r), 0.0, 1.0) * smooth(-0.5 * r, 0.5 * r, px);
        u -= u0 * depth * std::exp(-py * py / (2.0 * sigma * sigma));
        // The eddies: shed in turn from each side, carried down, spinning
        // (the near side's clockwise, as the current over it runs faster
        // than the wake under it; the far side's the other way).
        const double fade_across = std::clamp((side - std::fabs(py)) / (1.5 * r), 0.0, 1.0);
        const double strength = 2.0 * u0 * 2.0 * r; // circulation (m^2/s) as it leaves
        for (int s = 0; s < 2; ++s) {
            const double sign = s == 0 ? 1.0 : -1.0;
            double ph = s == 0 ? phase : phase + 0.5;
            ph -= std::floor(ph);
            const double at = (px - r) / spacing - ph;
            const double k0 = std::floor(at);
            for (int j = 0; j < 2; ++j) {
                const double kk = k0 + j;
                if (kk < 0.0 || kk >= k_obstacle_eddies) continue;
                const double age = kk + ph; // in sheddings, since it left
                const double gone = 1.0 - age / k_obstacle_eddies;
                const double weight = smooth(0.0, 0.3, age) * gone * gone;
                if (weight <= 0.0) continue;
                const double vx = r + spacing * age;
                const double moved = vx - r;
                const double vy = sign * r * (1.0 + 0.12 * moved / spacing);
                const double core = 0.35 * r * std::sqrt(1.0 + moved / r);
                // (Felt within a spacing along of it, faded out there: only the two each side of a
                // point are summed, so one dropped as the point passes is none by then.)
                const double along = 1.0 - smooth(0.5 * spacing, spacing, std::fabs(px - vx));
                const double gamma = -sign * strength * weight * fade_across * along;
                const double ex = px - vx, ey = py - vy;
                const double d2 = ex * ex + ey * ey;
                const double c2 = core * core;
                const double q = d2 > 1e-12 * c2 ? gamma / (2.0 * 3.14159265358979) * (1.0 - std::exp(-d2 / c2)) / d2
                                                 : gamma / (2.0 * 3.14159265358979 * c2);
                u += -q * ey;
                v += q * ex;
                // Its dip (the spin's low pressure: as a whirlpool's).
                const double spin = gamma / (2.0 * 3.14159265358979 * core);
                h -= 0.69 * spin * spin / k_gravity * std::exp(-d2 / c2);
            }
        }
    }
    // (Kept within reason: at most three times the current, and its own radius high.)
    const double most = 3.0 * u0;
    const double change = std::hypot(u, v);
    if (change > most) {
        u *= most / change;
        v *= most / change;
    }
    const double tall = std::min(r, 1.5);
    h /= std::sqrt(1.0 + (h / tall) * (h / tall)); // (rounded off toward it, as the shader's)
    out.flow_x = u * f.ex + v * nx;
    out.flow_z = u * f.ez + v * nz;
    out.height = h;
    return out;
}

} // namespace giant::world
