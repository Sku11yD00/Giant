#include "voxel_lamps.h"

#include "lights.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::render {

namespace {

constexpr i64 k_most_cells = 64; // a lamp or brick spanning more looks at all

bool usable(const LocalLight& l) {
    return std::isfinite(l.position.x + l.position.y + l.position.z) && l.intensity > 0.0f &&
           std::isfinite(l.intensity) && std::isfinite(l.color.x + l.color.y + l.color.z) &&
           std::max({l.color.x, l.color.y, l.color.z}) > 0.0f;
}

DVec3 to_d(const Vec3& v) { return {v.x, v.y, v.z}; }

// Grid g's cells are k_voxel_lamp_cell * 2^g across.
double cell_size(u32 g) { return k_voxel_lamp_cell * static_cast<double>(u64{1} << g); }
i64 cell_of(double v, double size) { return static_cast<i64>(std::floor(v / size)); }

u64 key(i64 x, i64 y, i64 z) {
    const auto part = [](i64 v) { return static_cast<u64>(v) & 0x1fffffull; };
    return part(x) | (part(y) << 21) | (part(z) << 42);
}

// Squared distance from a point to a box.
double distance2(const DVec3& p, const DVec3& lo, const DVec3& hi) {
    const double dx = std::max({lo.x - p.x, 0.0, p.x - hi.x});
    const double dy = std::max({lo.y - p.y, 0.0, p.y - hi.y});
    const double dz = std::max({lo.z - p.z, 0.0, p.z - hi.z});
    return dx * dx + dy * dy + dz * dz;
}

} // namespace

void VoxelLamps::drop() {
    for (gpu::LightJob& j : m_jobs) j.lamp_count = 0;
    m_lights.clear();
    m_entries.clear();
    m_listed = 0;
    m_merged = 0;
}

void VoxelLamps::list(std::span<const LocalLight> lights, std::span<const gpu::LightJob> in,
                      const voxel::Clipmap& clipmap, const DVec3& camera) {
    m_jobs.assign(in.begin(), in.end());
    std::vector<gpu::LightJob>& jobs = m_jobs;
    m_lamps.clear();
    for (std::vector<u32>& big : m_big) big.clear();
    m_lights.clear();
    m_entries.clear();
    m_listed = 0;
    m_merged = 0;
    for (u32 g = 0; g < k_voxel_lamp_grids; ++g) {
        if ((m_filled & (1u << g)) == 0) continue; // (emptied already)
        std::unordered_map<u64, std::vector<u32>>& grid = m_grid[g];
        usize used_cells = 0;
        for (auto& [k, cell] : grid) {
            used_cells += cell.empty() ? 0u : 1u;
            cell.clear();
        }
        if (grid.size() > 4096 && grid.size() > used_cells * 4) grid.clear(); // (lamps moved on)
    }
    m_filled = 0;
    for (gpu::LightJob& j : jobs) {
        j.lamp_first = 0;
        j.lamp_count = 0;
    }
    if (jobs.empty()) return;
    // The grids this frame's bricks look in (the finest whose cells are at
    // least the brick's size, else the coarsest): only those are filled.
    const auto grid_for = [](double size) {
        u32 g = 0;
        while (g + 1 < k_voxel_lamp_grids && cell_size(g) < size) ++g;
        return g;
    };
    u32 needed = 0;
    for (const gpu::LightJob& j : jobs) {
        if (gpu::light_job_level(j) < clipmap.levels()) needed |= 1u << grid_for(clipmap.brick_size(gpu::light_job_level(j)));
    }
    m_filled = needed;
    for (u32 i = 0; i < lights.size(); ++i) {
        const LocalLight& l = lights[i];
        if (!usable(l)) continue;
        Vec3 c;
        float r;
        light_bounds(l, camera, c, r);
        if (!std::isfinite(c.x + c.y + c.z + r)) continue;
        Lamp lamp;
        lamp.source = i;
        lamp.center = camera + DVec3{c.x, c.y, c.z};
        lamp.radius = static_cast<double>(r) * (1.0 + 1e-3) + 1e-3;
        lamp.power = std::max({l.color.x, l.color.y, l.color.z}) * l.intensity;
        float share = 1.0f;
        if (l.kind == LightKind::spot) {
            const float outer = std::isfinite(l.outer_angle) ? std::clamp(l.outer_angle, 0.001f, 1.5533f) : 1.5533f;
            share = 1.0f - std::cos(outer);
        } else if (l.kind == LightKind::rect) {
            share = 0.5f; // (cos over its half)
        }
        const float sent = l.intensity * share;
        lamp.sent = {std::min(std::max(l.color.x, 0.0f) * sent, 1e9f), std::min(std::max(l.color.y, 0.0f) * sent, 1e9f),
                     std::min(std::max(l.color.z, 0.0f) * sent, 1e9f)};
        lamp.position = l.position;
        lamp.range = light_reach(l);
        const u32 at = static_cast<u32>(m_lamps.size());
        m_lamps.push_back(lamp);
        for (u32 g = 0; g < k_voxel_lamp_grids; ++g) {
            if ((needed & (1u << g)) == 0) continue;
            const double s = cell_size(g);
            const i64 x0 = cell_of(lamp.center.x - lamp.radius, s), x1 = cell_of(lamp.center.x + lamp.radius, s);
            const i64 y0 = cell_of(lamp.center.y - lamp.radius, s), y1 = cell_of(lamp.center.y + lamp.radius, s);
            const i64 z0 = cell_of(lamp.center.z - lamp.radius, s), z1 = cell_of(lamp.center.z + lamp.radius, s);
            if ((x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > k_most_cells) {
                m_big[g].push_back(at);
                continue;
            }
            for (i64 z = z0; z <= z1; ++z)
                for (i64 y = y0; y <= y1; ++y)
                    for (i64 x = x0; x <= x1; ++x) m_grid[g][key(x, y, z)].push_back(at);
        }
    }
    if (m_lamps.empty()) return;

    std::vector<Pick>& picks = m_picks;
    for (gpu::LightJob& j : jobs) {
        if (gpu::light_job_level(j) >= clipmap.levels()) continue;
        const voxel::BrickCoord b{j.brick[0], j.brick[1], j.brick[2]};
        const DVec3 lo = clipmap.brick_min(gpu::light_job_level(j), b);
        const double size = clipmap.brick_size(gpu::light_job_level(j));
        const DVec3 hi = lo + DVec3{size, size, size};
        ++m_stamp;
        picks.clear();
        const auto consider = [&](u32 at) {
            Lamp& lamp = m_lamps[at];
            if (lamp.stamp == m_stamp) return;
            lamp.stamp = m_stamp;
            if (distance2(lamp.center, lo, hi) > lamp.radius * lamp.radius) return;
            // Brightness at the brick (from the light itself, not its sphere).
            const double d2 = distance2(lamp.position, lo, hi);
            picks.push_back({at, double(lamp.power) / std::max(d2, 0.25)});
        };
        const u32 g = grid_for(size); // (it spans at most two of its cells a side)
        const double s = cell_size(g);
        // (Its far faces are not in it: a brick as big as the cells lies in
        // one. A lamp only touching a far face lights nothing there.)
        const i64 x0 = cell_of(lo.x, s), x1 = cell_of(std::nextafter(hi.x, lo.x), s);
        const i64 y0 = cell_of(lo.y, s), y1 = cell_of(std::nextafter(hi.y, lo.y), s);
        const i64 z0 = cell_of(lo.z, s), z1 = cell_of(std::nextafter(hi.z, lo.z), s);
        if ((x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > std::max<i64>(k_most_cells, i64(m_lamps.size()))) {
            for (u32 at = 0; at < m_lamps.size(); ++at) consider(at);
        } else {
            for (const u32 at : m_big[g]) consider(at);
            const std::unordered_map<u64, std::vector<u32>>& grid = m_grid[g];
            for (i64 z = z0; z <= z1; ++z)
                for (i64 y = y0; y <= y1; ++y)
                    for (i64 x = x0; x <= x1; ++x) {
                        const auto it = grid.find(key(x, y, z));
                        if (it == grid.end()) continue;
                        for (const u32 at : it->second) consider(at);
                    }
        }
        if (picks.empty()) continue;
        j.lamp_first = static_cast<u32>(m_entries.size());
        // Lamps and what glows (LocalLight::glow) apart: neither takes the other's places, nor is one with it.
        const auto glows = std::partition(picks.begin(), picks.end(),
                                          [&](const Pick& p) { return !lights[m_lamps[p.lamp].source].glow; });
        for (const std::span<Pick> of : {std::span<Pick>(picks.begin(), glows), std::span<Pick>(glows, picks.end())}) {
            if (of.empty()) continue;
            if (of.size() > k_max_voxel_lamps && size / 8.0 >= k_voxel_lamp_merge) {
                merge(of, lights, lo, size, camera);
                continue;
            }
            if (of.size() > k_max_voxel_lamps && lights[m_lamps[of[0].lamp].source].glow) {
                share_out(of, lights, lo, size, camera);
                continue;
            }
            const usize keep = std::min<usize>(of.size(), k_max_voxel_lamps);
            std::partial_sort(of.begin(), of.begin() + static_cast<std::ptrdiff_t>(keep), of.end(),
                              [](const Pick& x, const Pick& y) {
                                  return x.score != y.score ? x.score > y.score : x.lamp < y.lamp;
                              });
            for (usize k = 0; k < keep; ++k) m_entries.push_back(record(of[k].lamp, lights, camera));
        }
        j.lamp_count = static_cast<u32>(m_entries.size()) - j.lamp_first;
    }
}

u32 VoxelLamps::record(u32 at, std::span<const LocalLight> lights, const DVec3& camera) {
    Lamp& lamp = m_lamps[at];
    if (lamp.gpu == ~0u) {
        lamp.gpu = static_cast<u32>(m_lights.size());
        m_lights.push_back(to_gpu(lights[lamp.source], camera));
    }
    count(lamp);
    return lamp.gpu;
}

void VoxelLamps::count(Lamp& lamp) {
    if (!lamp.counted) {
        lamp.counted = true;
        ++m_listed;
    }
}

namespace {

// What a light of intensity 1 gives a brick (its middle, its size), on average over it: nothing behind a rect's face.
double given_at(const DVec3& at, const Vec3& facing, bool rect, double range, double source, const DVec3& centre, double size) {
    const DVec3 to = centre - at;
    const double d2 = std::max(dot(to, to), 0.25 * size * size) + source * source;
    const double q = dot(to, to) / std::max(range * range, 1e-9);
    const double window = std::clamp(1.0 - q * q, 0.0, 1.0);
    double cone = 1.0;
    if (rect) {
        const DVec3 way = to_d(facing);
        const double front = dot(to, way);
        const double half = 0.5 * size * (std::fabs(way.x) + std::fabs(way.y) + std::fabs(way.z));
        // (The brick's part before the face, and how far before it that is.)
        cone = (front >= half ? front : front <= -half ? 0.0 : (front + half) * (front + half) / (4.0 * half)) / std::sqrt(d2);
    }
    return std::min(cone, 1.0) * window * window / d2;
}

// ...and the same for one that reaches only part of it: its eighths each, averaged.
double given(const DVec3& at, const Vec3& facing, bool rect, double range, double source, const DVec3& centre, double size) {
    if (range > 2.0 * size) return given_at(at, facing, rect, range, source, centre, size);
    double sum = 0.0;
    for (u32 i = 0; i < 8; ++i) {
        const DVec3 off{(i & 1u) != 0 ? 0.25 : -0.25, (i & 2u) != 0 ? 0.25 : -0.25, (i & 4u) != 0 ? 0.25 : -0.25};
        sum += given_at(at, facing, rect, range, source, centre + off * size, 0.5 * size);
    }
    return sum / 8.0;
}

double along(const DVec3& v, u32 axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

} // namespace

VoxelLamps::Group VoxelLamps::group(u32 first, u32 count, const DVec3& centre) const {
    Group g{first, count, 0.0, 0.0, 0, 0.0};
    DVec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300}, sum{};
    for (u32 i = first; i < first + count; ++i) {
        const Part& p = m_shares[i];
        const DVec3& at = m_lamps[p.lamp].position;
        g.score += p.score;
        sum = sum + at * p.score;
        lo = {std::min(lo.x, at.x), std::min(lo.y, at.y), std::min(lo.z, at.z)};
        hi = {std::max(hi.x, at.x), std::max(hi.y, at.y), std::max(hi.z, at.z)};
    }
    if (count < 2) return g;
    const DVec3 wide = hi - lo, middle = sum * (1.0 / g.score);
    g.axis = wide.x >= wide.y && wide.x >= wide.z ? 0u : wide.y >= wide.z ? 1u : 2u;
    g.middle = std::clamp(along(middle, g.axis), along(lo, g.axis), along(hi, g.axis));
    g.worth = g.score * std::min(length(wide) / std::max(length(middle - centre), 1e-3), 4.0);
    return g;
}

void VoxelLamps::share_out(std::span<const Pick> picks, std::span<const LocalLight> lights, const DVec3& lo, double size,
                           const DVec3& camera) {
    const DVec3 centre = lo + DVec3{size, size, size} * 0.5, hi = lo + DVec3{size, size, size};
    const usize first = m_entries.size();
    m_own.clear();
    m_near.clear();
    m_shares.clear();
    m_groups.clear();
    for (const Pick& p : picks) {
        const Lamp& lamp = m_lamps[p.lamp];
        const LocalLight& l = lights[lamp.source];
        const bool rect = l.kind == LightKind::rect;
        const double gives = given(lamp.position, l.direction, rect, lamp.range, light_source(l, lamp.range), centre, size);
        // (One that lies in the brick is in its list whatever it gives it: its own voxels glow by it.)
        if (rect ? distance2(lamp.position, lo, hi) <= std::pow(0.5 * double(std::max(l.width, l.height)) + 0.125 * size, 2.0)
                 : distance2(lamp.position, lo, hi) <= std::pow(0.125 * size + double(l.source_radius), 2.0)) {
            m_own.push_back({p.lamp, double(lamp.power)});
        }
        // (It may reach a corner only, and give the eighths' middles nothing.)
        if (double(lamp.range) < size) m_near.push_back({p.lamp, std::max(gives, 1e-9) * double(lamp.power)});
        if (!(gives > 0.0)) continue; // (its back to all of the brick)
        u32 way = 0;
        if (rect) {
            const Vec3& d = l.direction;
            const Vec3 a{std::fabs(d.x), std::fabs(d.y), std::fabs(d.z)};
            way = a.x >= a.y && a.x >= a.z ? (d.x > 0.0f ? 1u : 2u) : a.y >= a.z ? (d.y > 0.0f ? 3u : 4u) : (d.z > 0.0f ? 5u : 6u);
        }
        m_shares.push_back({p.lamp, gives, gives * double(lamp.power), way});
    }
    // Those that reach only a part of the brick cost its other voxels nothing: alone, the ones that give most.
    if (m_near.size() > k_max_voxel_near_glows) {
        std::nth_element(m_near.begin(), m_near.begin() + k_max_voxel_near_glows, m_near.end(),
                         [](const Pick& a, const Pick& b) { return a.score != b.score ? a.score > b.score : a.lamp < b.lamp; });
        m_near.resize(k_max_voxel_near_glows);
    }
    for (const Pick& p : m_near) {
        m_entries.push_back(record(p.lamp, lights, camera));
        m_lamps[p.lamp].stamp = ~u64{0};
    }
    std::erase_if(m_shares, [this](const Part& p) { return m_lamps[p.lamp].stamp == ~u64{0}; });
    std::sort(m_shares.begin(), m_shares.end(), [](const Part& a, const Part& b) { return a.way != b.way ? a.way < b.way : a.lamp < b.lamp; });
    for (u32 i = 0; i < m_shares.size();) {
        u32 end = i + 1;
        while (end < m_shares.size() && m_shares[end].way == m_shares[i].way) ++end;
        m_groups.push_back(group(i, end - i, centre));
        i = end;
    }
    static_assert(k_max_voxel_lamps >= 7, "a light for each way at least");
    // The one it matters most for in two, until the places are taken.
    while (m_groups.size() < k_max_voxel_lamps) {
        const auto most = std::max_element(m_groups.begin(), m_groups.end(), [](const Group& a, const Group& b) { return a.worth < b.worth; });
        if (most == m_groups.end() || !(most->worth > 0.0)) break;
        const Group g = *most;
        const auto begin = m_shares.begin() + g.first;
        const auto half = std::partition(begin, begin + g.count,
                                         [&](const Part& p) { return along(m_lamps[p.lamp].position, g.axis) <= g.middle; });
        const u32 left = static_cast<u32>(half - begin);
        if (left == 0 || left == g.count) { // (rounding: no way to tell them apart)
            most->worth = 0.0;
            continue;
        }
        *most = group(g.first, left, centre);
        m_groups.push_back(group(g.first + left, g.count - left, centre));
    }
    for (const Group& g : m_groups) {
        const Part& one = m_shares[g.first];
        if (g.count == 1) {
            m_entries.push_back(record(one.lamp, lights, camera));
            continue;
        }
        Vec3 total{}, facing{}, sent{};
        DVec3 sum{};
        for (u32 i = g.first; i < g.first + g.count; ++i) {
            const Part& p = m_shares[i];
            Lamp& lamp = m_lamps[p.lamp];
            const LocalLight& l = lights[lamp.source];
            total = total + l.color * static_cast<float>(l.intensity * p.gives);
            sent = sent + l.color * l.intensity;
            facing = facing + l.direction * static_cast<float>(p.score / g.score);
            sum = sum + lamp.position * p.score;
            count(lamp);
        }
        LocalLight merged;
        merged.glow = true;
        merged.kind = one.way != 0 ? LightKind::rect : LightKind::point;
        merged.direction = one.way != 0 ? normalize_or_zero(facing) : facing;
        merged.position = sum * (1.0 / g.score);
        // Where they are: among them, or at the nearest of them where they lie at different depths (what
        // is between could be inside a wall).
        double apart = 1e300, deep = 0.0, spread = 0.0;
        const DVec3 middle = merged.position;
        for (u32 i = g.first; i < g.first + g.count; ++i) {
            const DVec3 off = m_lamps[m_shares[i].lamp].position - middle;
            deep = std::max(deep, one.way != 0 ? std::fabs(dot(off, to_d(merged.direction))) : length(off));
            spread += dot(off, off) * m_shares[i].score / g.score;
            if (length(off) < apart) {
                apart = length(off);
                merged.position = m_lamps[m_shares[i].lamp].position;
            }
        }
        if (deep < 0.3) merged.position = middle;
        double reach = 0.0;
        for (u32 i = g.first; i < g.first + g.count; ++i) {
            const Lamp& lamp = m_lamps[m_shares[i].lamp];
            reach = std::max(reach, length(lamp.position - merged.position) + double(lamp.range));
        }
        merged.range = static_cast<float>(reach);
        merged.source_radius = static_cast<float>(0.5 * std::sqrt(spread));
        merged.width = merged.height = std::max(2.0f * merged.source_radius, 0.01f); // (a rect's is half its size)
        const double source = light_source(merged, merged.range);
        // As bright as gives the brick what they all do.
        const double gives = given(merged.position, merged.direction, one.way != 0, reach, source, centre, size);
        const float peak = std::max({total.x, total.y, total.z});
        // (No more than they send: seen almost from behind, what it gives the brick tells nothing of how bright it is.)
        const float sends = std::max({sent.x, sent.y, sent.z});
        merged.intensity = static_cast<float>(std::min(double(peak) / std::max(gives, 1e-12), double(sends)));
        if (!(peak > 0.0f) || !(merged.intensity > 0.0f)) {
            m_entries.push_back(record(one.lamp, lights, camera));
            continue;
        }
        merged.color = total * (1.0f / peak);
        m_entries.push_back(static_cast<u32>(m_lights.size()));
        m_lights.push_back(to_gpu(merged, camera));
        m_lights.back().glow = gpu::k_light_glows_together;
        ++m_merged;
    }
    if (m_own.size() > k_max_voxel_lamps) {
        std::nth_element(m_own.begin(), m_own.begin() + k_max_voxel_lamps, m_own.end(),
                         [](const Pick& a, const Pick& b) { return a.score != b.score ? a.score > b.score : a.lamp < b.lamp; });
        m_own.resize(k_max_voxel_lamps);
    }
    const usize lit_by = m_entries.size();
    for (const Pick& p : m_own) {
        const u32 at = record(p.lamp, lights, camera);
        const auto from = m_entries.begin() + static_cast<std::ptrdiff_t>(first), to = m_entries.begin() + static_cast<std::ptrdiff_t>(lit_by);
        if (std::find(from, to, at) == to) m_entries.push_back(at | gpu::k_lamp_entry_own);
    }
}

void VoxelLamps::merge(std::span<const Pick> picks, std::span<const LocalLight> lights,
                       const DVec3& lo, double size, const DVec3& camera) {
    // Lamps inside the brick reaching no further than an eighth of it are
    // merged by eighth; the rest (bigger, or from outside) keep their own,
    // as do merged eighths, the brightest at the brick first.
    std::array<std::vector<u32>, 8>& parts = m_parts;
    for (std::vector<u32>& part : parts) part.clear();
    std::array<double, 8> part_score{};
    m_items.clear();
    for (const Pick& p : picks) {
        const Lamp& lamp = m_lamps[p.lamp];
        const DVec3 at = lamp.position;
        const bool inside = at.x >= lo.x && at.y >= lo.y && at.z >= lo.z && at.x < lo.x + size &&
                            at.y < lo.y + size && at.z < lo.z + size;
        if (inside && double(lamp.range) <= size * 0.5) {
            const u32 o = (at.x >= lo.x + size * 0.5 ? 1u : 0u) | (at.y >= lo.y + size * 0.5 ? 2u : 0u) |
                          (at.z >= lo.z + size * 0.5 ? 4u : 0u);
            parts[o].push_back(p.lamp);
            part_score[o] += p.score;
        } else {
            m_items.push_back({p.lamp, p.score, false});
        }
    }
    for (u32 o = 0; o < 8; ++o) {
        if (!parts[o].empty()) m_items.push_back({o, part_score[o], true});
    }
    const usize keep = std::min<usize>(m_items.size(), k_max_voxel_lamps);
    std::partial_sort(m_items.begin(), m_items.begin() + static_cast<std::ptrdiff_t>(keep), m_items.end(),
                      [](const Item& x, const Item& y) {
                          if (x.score != y.score) return x.score > y.score;
                          return x.part != y.part ? x.part : x.at < y.at;
                      });
    for (usize k = 0; k < keep; ++k) {
        const Item& item = m_items[k];
        if (!item.part) {
            m_entries.push_back(record(item.at, lights, camera));
            continue;
        }
        const std::vector<u32>& part = parts[item.at];
        if (part.size() == 1) {
            m_entries.push_back(record(part[0], lights, camera));
            continue;
        }
        // Summed at their centre (weighted by power), reaching as far as
        // they all do; a spot counts as the point light sending as much
        // light down its cone (all of it lands on the coarse ground).
        Vec3 total{};
        DVec3 centre{};
        double weight = 0.0;
        for (const u32 at : part) {
            Lamp& lamp = m_lamps[at];
            const Vec3 c = lamp.sent;
            total = total + c;
            const double w = std::max({c.x, c.y, c.z});
            centre = centre + lamp.position * w;
            weight += w;
            count(lamp);
        }
        centre = weight > 0.0 ? centre * (1.0 / weight) : m_lamps[part[0]].position;
        double reach = 0.0;
        for (const u32 at : part) {
            const Lamp& lamp = m_lamps[at];
            reach = std::max(reach, length(lamp.position - centre) + double(lamp.range));
        }
        const float peak = std::max({total.x, total.y, total.z});
        if (!(peak > 0.0f) || !std::isfinite(peak)) continue;
        LocalLight merged;
        merged.position = centre;
        merged.kind = LightKind::point;
        merged.range = static_cast<float>(reach);
        merged.intensity = peak;
        merged.color = total * (1.0f / peak);
        merged.source_radius = 0.0f;
        merged.glow = lights[m_lamps[part[0]].source].glow;
        m_entries.push_back(static_cast<u32>(m_lights.size()));
        m_lights.push_back(to_gpu(merged, camera));
        ++m_merged;
    }
}

} // namespace giant::render
