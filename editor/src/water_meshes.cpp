#include "water_meshes.h"

#include "giant/world/water.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace giant::editor {

namespace {

double cross(const world::WaterPoint& o, const world::WaterPoint& a, const world::WaterPoint& b,
             const world::WaterPoint& c) {
    return world::shore_turn(o, a, b, c);
}

render::WaterVertex vertex(double x, double y, double z, float flow_x, float flow_z) {
    render::WaterVertex v;
    v.position = DVec3{x, y, z};
    v.flow_x = flow_x;
    v.flow_z = flow_z;
    return v;
}

// The height a body is put in order by (a river: its highest point).
double order_level(const world::Water& w) {
    if (w.kind != world::WaterKind::river || w.path.empty()) return w.level;
    float top = w.path[0].level;
    for (const world::RiverPoint& p : w.path) top = std::max(top, p.level);
    return top;
}

constexpr float k_still_level = 0.25f; // metres a river's surface may be off still water's level and run into it

// A river's points that lie in a lake at its ends, or the sea at its last
// (its first ones up to the first that does not, and its last ones
// likewise), 1 each: there
// its current spreads out into still water (the river's mouth: WaterMeshes'
// plume), so where a river runs on into a lake (as the ground recipe's do,
// over the lake's edge) its flow fades out in the lake, not at a line. A lake
// counts where the river's surface is at its level (within k_still_level) and
// inside its shore; the sea wherever the river is at its level. Empty: none,
// or not a river.
std::vector<u8> still_ends(std::span<const world::Water> water, const world::Water& river) {
    std::vector<u8> still;
    if (river.kind != world::WaterKind::river || !river.visible || river.path.size() < 2) return still;
    const auto in_lake = [&](const world::RiverPoint& p, bool sea) {
        for (const world::Water& l : water) {
            if (l.kind == world::WaterKind::river || !l.visible || !(std::fabs(l.level - p.level) <= k_still_level)) {
                continue;
            }
            if (l.kind == world::WaterKind::sea) {
                if (sea) return true;
                continue;
            }
            double x0, z0, x1, z1, nearness = 0.0;
            if (!world::water_bounds(l, x0, z0, x1, z1) || p.x < x0 || p.x > x1 || p.z < z0 || p.z > z1) continue;
            if (world::water_part_at(l, 0, p.x, p.z, nearness)) return true;
        }
        return false;
    };
    const usize n = river.path.size();
    usize front = 0, back = 0;
    // (The sea, which lies everywhere at its level, only at the river's last end: where it
    // flows out to sea, not along a coastal plain near its level.)
    while (front < n && in_lake(river.path[front], false)) ++front;
    while (back < n - front && in_lake(river.path[n - 1 - back], true)) ++back;
    if (front == 0 && back == 0) return still;
    still.assign(n, 0);
    for (usize p = 0; p < front; ++p) still[p] = 1;
    for (usize p = 0; p < back; ++p) still[n - 1 - p] = 1;
    return still;
}

// The still water a river's end lies in, which its plume is kept inside: a
// lake at its level (within k_still_level) whose shore holds it, else (at its
// last end only: `sea`) the sea at its level. Null: none.
const world::Water* still_at(std::span<const world::Water> water, const world::RiverPoint& p, bool sea) {
    const world::Water* found_sea = nullptr;
    for (const world::Water& l : water) {
        if (l.kind == world::WaterKind::river || !l.visible || !(std::fabs(l.level - p.level) <= k_still_level)) continue;
        if (l.kind == world::WaterKind::sea) {
            if (sea && found_sea == nullptr) found_sea = &l;
            continue;
        }
        double x0, z0, x1, z1, nearness = 0.0;
        if (!world::water_bounds(l, x0, z0, x1, z1) || p.x < x0 || p.x > x1 || p.z < z0 || p.z > z1) continue;
        if (world::water_part_at(l, 0, p.x, p.z, nearness)) return &l;
    }
    return found_sea;
}

// The still water a river's plumes are kept inside (the bodies its ends lie
// in: their kinds, levels and shores), summed up: the river is cut again when
// it changes, and not when other water does.
u64 still_key(std::span<const world::Water> water, const world::Water& river) {
    u64 h = 1469598103934665603ull;
    const auto mix = [&h](u64 v) { h = (h ^ v) * 1099511628211ull; };
    const auto bits = [](double d) {
        u64 u = 0;
        std::memcpy(&u, &d, sizeof u);
        return u;
    };
    for (const bool last : {false, true}) {
        const world::Water* l = still_at(water, last ? river.path.back() : river.path.front(), last);
        if (l == nullptr) {
            mix(0);
            continue;
        }
        mix(static_cast<u64>(l->kind) + 1);
        mix(bits(static_cast<double>(l->level)));
        for (const world::WaterPoint& q : l->outline) {
            mix(bits(q.x));
            mix(bits(q.z));
        }
    }
    return h;
}

// A value from 0 to 1 that wanders smoothly over a plane, one a unit apart (a river's lips, step_bow).
double wander(double u, double v) {
    const auto at = [](i64 x, i64 y) {
        u32 h = static_cast<u32>(x) * 0x9E3779B1u ^ static_cast<u32>(y) * 0x85EBCA77u;
        h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
        h = (h ^ (h >> 12)) * 0x297A2D39u;
        return static_cast<double>((h ^ (h >> 15)) & 0xffffu) / 65535.0;
    };
    const double fu = std::floor(u), fv = std::floor(v);
    const i64 x = static_cast<i64>(fu), y = static_cast<i64>(fv);
    const auto ease = [](double t) { return t * t * (3.0 - 2.0 * t); };
    const double a = ease(u - fu), b = ease(v - fv);
    return (at(x, y) * (1.0 - a) + at(x + 1, y) * a) * (1.0 - b) + (at(x, y + 1) * (1.0 - a) + at(x + 1, y + 1) * a) * b;
}

double smooth01(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

constexpr double k_g = 9.81;

} // namespace

bool WaterMeshes::steps_in_width(std::span<const world::RiverPoint> path) {
    for (usize q = 0; q + 1 < path.size(); ++q) {
        const double step = std::fabs(static_cast<double>(path[q + 1].width) - path[q].width);
        if (step > k_ease_jump && step > 1.5 * k_width_ease * std::hypot(path[q + 1].x - path[q].x, path[q + 1].z - path[q].z)) return true;
    }
    return false;
}

bool WaterMeshes::ease_widths(std::vector<world::RiverPoint>& path, const Ground& ground) {
    if (!ground || path.size() < 2) return false;
    struct Way {
        double x, z;
    };
    // The way from `a` to `b`, none if they are in one place.
    const auto way_of = [](const world::RiverPoint& a, const world::RiverPoint& b) -> std::optional<Way> {
        const double run = std::hypot(b.x - a.x, b.z - a.z);
        if (!(run > 1e-6)) return std::nullopt;
        return Way{(b.x - a.x) / run, (b.z - a.z) / run};
    };
    // How wide, from `own` to `want`, it can be laid at `p` (coming the way `in`, going on the way `on`) under ground
    // that stands over it all the way out on both sides.
    const auto hidden = [&](const world::RiverPoint& p, const Way& in, const Way& on, double own, double want) {
        const auto over = [&](double x, double z) {
            const std::optional<double> g = ground(p.x + x, p.z + z);
            return g && *g > static_cast<double>(p.level);
        };
        const auto both = [&](const Way& way, double off) { return over(-way.z * off, way.x * off) && over(way.z * off, -way.x * off); };
        const bool bends = in.x * on.x + in.z * on.z < 1.0 - 1e-6;
        double half = 0.5 * own;
        while (half < 0.5 * want) {
            const double off = std::min(half + k_ease_look, 0.5 * want);
            if (!both(in, off) || (bends && !both(on, off))) break;
            half = off;
        }
        return 2.0 * half;
    };
    // Where it keeps its own width, by level metres down the river: from each lip of a waterfall to past where a sheet
    // thrown off it at the quickest (fall_lip_speed), as wide as the river under it, comes down on the river; and about
    // each sharp bend as far as its widened corner reaches, over ground no look square to the river sees.
    struct Kept {
        double from, to;
    };
    std::vector<Kept> kept;
    double length = 0.0;
    {
        const usize n = path.size();
        std::vector<double> down(n, 0.0); // level metres to each point
        double widest = 0.0;
        for (usize q = 0; q < n; ++q) {
            if (q > 0) down[q] = down[q - 1] + std::hypot(path[q].x - path[q - 1].x, path[q].z - path[q - 1].z);
            widest = std::max(widest, static_cast<double>(path[q].width));
        }
        length = down.back();
        std::optional<Way> before;
        for (usize q = 0; q + 1 < n; ++q) {
            const double run = down[q + 1] - down[q], drop = static_cast<double>(path[q].level) - path[q + 1].level;
            if (std::fabs(drop) > 0.0 && std::fabs(drop) >= k_plunge_slope * run) {
                double to = down[q + 1];
                for (usize k = q + 1; k < n; ++k) { // (by a stretch's end it has met it, or it flies on)
                    const double fallen = std::max(static_cast<double>(path[q].level) - path[k].level, 0.0);
                    const double thrown = down[q] + k_fall_lip_most * std::sqrt(2.0 * fallen / k_g);
                    to = std::max(to, std::min(thrown, down[k]));
                    if (thrown <= down[k]) break;
                }
                kept.push_back({down[q], to + 1.0});
            }
            const std::optional<Way> on = way_of(path[q], path[q + 1]);
            if (before && on) {
                const double cosine = std::clamp(before->x * on->x + before->z * on->z, -1.0, 1.0);
                if (cosine < k_ease_bend) {
                    const double half = 0.5 * std::min(widest, path[q].width + k_ease_most);
                    const double corner = half * std::min(std::sqrt((1.0 - cosine) / std::max(1.0 + cosine, 1e-6)), 2.0) + 1.0;
                    kept.push_back({down[q] - corner, down[q] + corner});
                }
            }
            if (on) before = on;
        }
        std::ranges::sort(kept, {}, &Kept::from);
        usize last = 0;
        for (usize k = 1; k < kept.size(); ++k) { // (those that meet as one)
            if (kept[k].from <= kept[last].to) kept[last].to = std::max(kept[last].to, kept[k].to);
            else kept[++last] = kept[k];
        }
        if (!kept.empty()) kept.resize(last + 1);
    }
    const auto keeps = [&](double s) {
        const auto after = std::ranges::upper_bound(kept, s + 1e-3, {}, &Kept::from);
        return after != kept.begin() && s <= std::prev(after)->to + 1e-3;
    };
    bool any = false;
    // Down the river from its wide places, then up it.
    for (int way = 0; way < 2; ++way) {
        std::vector<world::RiverPoint> out;
        const usize n = path.size();
        bool easing = false, eased = false;
        double laid = 0.0, s = 0.0; // how wide it is laid, how far down this way
        out.push_back(path[0]);
        for (usize q = 0; q + 1 < n; ++q) {
            const world::RiverPoint &a = path[q], &b = path[q + 1];
            const double run = std::hypot(b.x - a.x, b.z - a.z), wa = a.width, wb = b.width, from = s;
            s += run;
            const std::optional<Way> in = way_of(a, b);
            if (!in) { // (one place: a step in its width or its level)
                easing = easing && wb <= wa + 1e-6 && a.level == b.level;
                out.push_back(b);
                if (easing) out.back().width = static_cast<float>(laid);
                continue;
            }
            const auto keeps_here = [&](double t) { return keeps(way == 0 ? from + run * t : length - from - run * t); };
            // (Room for the points yet to come, two at this look and one where the easing ends.)
            const auto room = [&] { return out.size() + (n - 1 - q) + 3 <= world::k_max_water_points; };
            if (!easing && wa - wb > k_ease_jump && wa - wb > 1.5 * k_width_ease * run && !keeps_here(0.0) && room()) {
                easing = true;
                laid = wa;
            }
            if (!easing) {
                out.push_back(b);
                continue;
            }
            const int looks = std::max(static_cast<int>(std::ceil(run)), 1);
            const double step = run / looks;
            const auto at = [&](int look, double width) {
                const double t = static_cast<double>(look) / looks;
                world::RiverPoint p = look == looks ? b : a;
                if (look > 0 && look < looks) {
                    p.x += (b.x - a.x) * t;
                    p.z += (b.z - a.z) * t;
                    p.level += (b.level - a.level) * static_cast<float>(t);
                }
                p.width = static_cast<float>(width);
                return p;
            };
            for (int look = 1; look <= looks; ++look) {
                if (!easing) {
                    if (look == looks) out.push_back(b);
                    continue;
                }
                const double own = wa + (wb - wa) * look / looks, want = std::min(laid - k_width_ease * step, own + k_ease_most);
                double wide = own;
                if (want > own && room() && !keeps_here(static_cast<double>(look) / looks)) {
                    Way on = *in;
                    if (look == looks && q + 2 < n) on = way_of(b, path[q + 2]).value_or(on);
                    wide = hidden(at(look, own), *in, on, own, want);
                }
                // Straight from point to point: one either side of where it leaves the easing's own line.
                const bool cut = std::fabs(wide - want) > 1e-6;
                if (cut && look > 1) {
                    const world::RiverPoint last = at(look - 1, laid);
                    if (out.back().x != last.x || out.back().z != last.z) out.push_back(last);
                }
                easing = wide > own;
                eased = eased || easing;
                laid = wide;
                if (cut || !easing || look == looks) out.push_back(look == looks && !easing ? b : at(look, wide));
            }
        }
        if (eased) {
            path = std::move(out);
            any = true;
        }
        std::reverse(path.begin(), path.end());
    }
    return any;
}

double WaterMeshes::fall_lip_speed(double flow) {
    const double f = std::isfinite(flow) ? std::max(flow, 0.0) : 0.0;
    return std::clamp(k_fall_lip * f, k_fall_lip_least, k_fall_lip_most);
}

std::optional<std::vector<world::Water>> WaterMeshes::meet_still(std::span<const world::Water> water, const Ground& ground) {
    std::optional<std::vector<world::Water>> out;
    // (Each body's bounds once, when first asked for: a shore may have thousands of points.)
    struct Bounds {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        bool made = false, any = false;
    };
    std::vector<Bounds> bounds(water.size());
    const auto may_hold = [&](usize k, const world::RiverPoint& p) {
        Bounds& b = bounds[k];
        if (!b.made) {
            b.made = true;
            b.any = world::water_bounds(water[k], b.x0, b.z0, b.x1, b.z1);
        }
        return b.any && p.x >= b.x0 && p.x <= b.x1 && p.z >= b.z0 && p.z <= b.z1;
    };
    const auto in_lake = [&](usize k, const world::RiverPoint& p) {
        double nearness = 0.0;
        return may_hold(k, p) && world::water_part_at(water[k], 0, p.x, p.z, nearness).has_value();
    };
    // (A tributary ends in its river, not in the sea a little under it.)
    const auto in_river = [&](usize own, const world::RiverPoint& p) {
        for (usize k = 0; k < water.size(); ++k) {
            const world::Water& r = water[k];
            if (k == own || r.kind != world::WaterKind::river || !r.visible || !may_hold(k, p)) continue;
            for (usize q = 0; q + 1 < r.path.size(); ++q) {
                double nearness = 0.0;
                const std::optional<world::WaterHere> here = world::water_part_at(r, q, p.x, p.z, nearness);
                if (here && std::fabs(here->level - p.level) <= k_meet_over) return true;
            }
        }
        return false;
    };
    for (usize i = 0; i < water.size(); ++i) {
        const world::Water& w = water[i];
        if (w.kind != world::WaterKind::river || !w.visible || w.path.size() < 2) continue;
        const world::RiverPoint& end = w.path.back();
        // The highest still water at its end (one it is at already: nothing to do).
        const world::Water* meets = nullptr;
        usize meets_at = 0;
        bool at_one = false;
        for (usize k = 0; k < water.size() && !at_one; ++k) {
            const world::Water& l = water[k];
            if (l.kind == world::WaterKind::river || !l.visible || !(end.level - l.level <= k_meet_over)) continue;
            const bool at_it = std::fabs(l.level - end.level) <= k_still_level;
            if (!at_it && meets != nullptr && !(l.level > meets->level)) continue;
            if (l.kind != world::WaterKind::sea && !in_lake(k, end)) continue;
            at_one = at_it;
            meets = &l;
            meets_at = k;
        }
        if (meets == nullptr || at_one) continue;
        const float level = meets->level;
        const bool sea = meets->kind == world::WaterKind::sea;
        std::vector<world::RiverPoint> path = w.path;
        const auto between = [](const world::RiverPoint& a, const world::RiverPoint& b, double t) {
            const float f = static_cast<float>(t);
            return world::RiverPoint{a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t, a.width + (b.width - a.width) * f, a.level + (b.level - a.level) * f};
        };
        if (end.level > level) {
            if (sea) {
                const std::optional<double> bed = ground ? ground(end.x, end.z) : std::nullopt;
                if (!bed || !(*bed < static_cast<double>(level))) continue;
            }
            if (in_river(i, end)) continue;
            const world::RiverPoint a = path[path.size() - 2];
            const double run = std::hypot(end.x - a.x, end.z - a.z), down = k_meet_widths * std::max(static_cast<double>(end.width), 1.0);
            if (run > 1.5 * down && path.size() < world::k_max_water_points) path.insert(path.end() - 1, between(a, end, 1.0 - down / run));
            path.back().level = level;
        } else {
            // (Its first point under the water with none over it after that.)
            usize under = path.size();
            while (under > 0 && path[under - 1].level < level) --under;
            if (under == 0) {
                if (sea || in_lake(meets_at, path.front())) {
                    path.clear();
                } else if (level - path.front().level <= k_meet_over) {
                    for (world::RiverPoint& p : path) p.level = level;
                } else {
                    continue;
                }
            } else {
                const world::RiverPoint a = path[under - 1], b = path[under];
                const double t = std::clamp((static_cast<double>(a.level) - level) / std::max(static_cast<double>(a.level) - b.level, 1e-9), 0.0, 1.0);
                world::RiverPoint at = between(a, b, t);
                at.level = level;
                // (No scrap of a stretch where it comes down to the level at one of its own points: that is the place.
                // By height too: a sheer fall's lip stands right over its foot.)
                const bool own = t * std::hypot(b.x - a.x, b.z - a.z) < 0.05 && a.level - level < 0.02f;
                if (own) path[under - 1].level = level;
                if (sea) {
                    path.resize(under);
                    if (!own) path.push_back(at);
                    if (path.size() < 2) path.clear();
                } else {
                    for (usize q = under; q < path.size(); ++q) path[q].level = level;
                    if (!own && path.size() < world::k_max_water_points) path.insert(path.begin() + static_cast<std::ptrdiff_t>(under), at);
                }
            }
        }
        if (!out) out.emplace(water.begin(), water.end());
        (*out)[i].path = std::move(path);
    }
    return out;
}

std::vector<WaterMeshes::FallSheet> WaterMeshes::fall_sheets(std::span<const world::Water> water,
                                                            const world::Water& river) {
    if (river.kind != world::WaterKind::river || river.path.size() < 2) return {};
    const world::Water* still = still_at(water, river.path.back(), true); // (as meet_still leaves them)
    return fall_sheets(river, still != nullptr, still != nullptr ? static_cast<double>(still->level) : 0.0);
}

std::vector<WaterMeshes::FallSheet> WaterMeshes::fall_sheets(const world::Water& river, bool still_below,
                                                            double still_level) {
    std::vector<FallSheet> out;
    const std::vector<world::RiverPoint>& path = river.path;
    const usize n = path.size();
    if (river.kind != world::WaterKind::river || !river.visible || n < 2 || !(river.flow > 0.0f) ||
        !std::isfinite(river.flow)) {
        return out;
    }

    const double speed = fall_lip_speed(river.flow);
    const double bend = k_g / (2.0 * speed * speed); // an arc falls this times the square of how far out it is
    // Level metres down the river to each point.
    std::vector<double> reach(n, 0.0);
    for (usize q = 0; q + 1 < n; ++q) {
        reach[q + 1] = reach[q] + std::hypot(path[q + 1].x - path[q].x, path[q + 1].z - path[q].z);
    }
    const auto run_of = [&](usize q) { return reach[q + 1] - reach[q]; };
    const auto steep = [&](usize q) {
        const double run = run_of(q);
        const double drop = static_cast<double>(path[q].level) - path[q + 1].level;
        return drop > 0.0 && (run < 1e-6 || drop / run >= k_plunge_slope);
    };
    // The way the river goes at stretch q: its own, or (no length) the last with any at or above
    // it, else the first below; else +x.
    const auto way_at = [&](usize q, double& tx, double& tz) {
        const auto of = [&](usize p) {
            const double len = run_of(p);
            if (!(len > 1e-6)) return false;
            tx = (path[p + 1].x - path[p].x) / len;
            tz = (path[p + 1].z - path[p].z) / len;
            return true;
        };
        for (usize p = std::min(q, n - 2) + 1; p-- > 0;) {
            if (of(p)) return;
        }
        for (usize p = q; p + 1 < n; ++p) {
            if (of(p)) return;
        }
        tx = 1.0;
        tz = 0.0;
    };
    // The river's last level: the still water's it ends in (the sheet lands on that), else its own.
    const double last_level =
        still_below && std::isfinite(still_level) && std::fabs(still_level - static_cast<double>(path[n - 1].level)) <= 1.0
            ? still_level
            : static_cast<double>(path[n - 1].level);
    for (usize top = 0; top + 1 < n;) {
        if (!steep(top)) {
            ++top;
            continue;
        }
        usize foot = top;
        while (foot + 1 < n && steep(foot)) ++foot;
        const double top_level = path[top].level;
        const double fell = top_level - static_cast<double>(path[foot].level);
        if (!(fell >= k_plunge_least)) {
            top = foot;
            continue;
        }
        const double from = reach[top];
        const double end = reach[n - 1] - from;
        const auto at = [&](usize q) { return reach[q] - from; };
        // The arcs thrown from each lip (the fall's points but its foot), as lines once the square
        // of the distance all share is taken off: level - bend * (a - a_lip)^2
        // = -bend * a^2 + (2 * bend * a_lip) * a + (level - bend * a_lip^2). The highest at a place is on
        // their upper hull; the lips come in order of slope, so it is built in one pass and walked in one.
        struct Line {
            double m, b;
        };
        std::vector<Line> hull;
        for (usize q = top; q < foot; ++q) {
            const double a = at(q);
            const Line line{2.0 * bend * a, static_cast<double>(path[q].level) - bend * a * a};
            if (!hull.empty() && line.m <= hull.back().m + 1e-12) continue; // (under a sheer lip: the upper one's)
            while (hull.size() >= 2) {
                const Line& h1 = hull[hull.size() - 2];
                const Line& h2 = hull.back();
                // h2 is never the highest if the new line passes h1 before h2 does.
                if ((line.b - h1.b) * (h2.m - h1.m) >= (h2.b - h1.b) * (line.m - h1.m)) {
                    hull.pop_back();
                } else {
                    break;
                }
            }
            hull.push_back(line);
        }
        usize on = 0; // (the hull's line highest at the place last asked for: the next is near it)
        const auto arc = [&](double a) {
            while (on + 1 < hull.size() && hull[on + 1].m * a + hull[on + 1].b >= hull[on].m * a + hull[on].b) ++on;
            while (on > 0 && hull[on - 1].m * a + hull[on - 1].b > hull[on].m * a + hull[on].b) --on;
            return hull[on].m * a + hull[on].b - bend * a * a;
        };
        // The river's own surface `a` along (past a sheer drop: below it; past its end: its last level).
        usize under = top;
        const auto surface = [&](double a, usize& stretch, double& part) {
            while (under > top && at(under) > a) --under;
            while (under + 1 < n && at(under + 1) <= a) ++under;
            if (under + 1 >= n) {
                stretch = n - 2;
                part = 1.0;
                return last_level;
            }
            const double run = at(under + 1) - at(under);
            stretch = under;
            part = run > 0.0 ? std::clamp((a - at(under)) / run, 0.0, 1.0) : 1.0;
            const double lower = under + 2 == n ? last_level : static_cast<double>(path[under + 1].level);
            return static_cast<double>(path[under].level) + (lower - path[under].level) * part;
        };
        FallSheet sheet;
        sheet.top = top;
        sheet.foot = foot;
        const double most = still_below ? std::numeric_limits<double>::infinity() : end;
        // A row `a` along: in the river's channel there (straight on past its end), at the arcs'
        // height or the river's own surface, whichever is higher, and never above the row before.
        const auto row_at = [&](double a) {
            FallRow r;
            const double thrown = arc(a);
            const double level = surface(a, r.stretch, r.part);
            r.along = a;
            r.air = thrown > level + 1e-4;
            r.y = r.air ? thrown : level;
            if (!sheet.rows.empty()) r.y = std::min(r.y, sheet.rows.back().y);
            const world::RiverPoint& p0 = path[r.stretch];
            const world::RiverPoint& p1 = path[r.stretch + 1];
            way_at(r.stretch, r.tx, r.tz);
            const double past = std::max(a - end, 0.0);
            r.x = p0.x + (p1.x - p0.x) * r.part + r.tx * past;
            r.z = p0.z + (p1.z - p0.z) * r.part + r.tz * past;
            r.past = past;
            r.half = 0.5 * std::max(static_cast<double>(p0.width) + (static_cast<double>(p1.width) - p0.width) * r.part, 0.0);
            return r;
        };
        const auto push = [&](const FallRow& r) {
            if (!sheet.rows.empty()) {
                const FallRow& last = sheet.rows.back();
                if (r.along - last.along < 1e-9 && std::fabs(r.y - last.y) < 1e-9) return; // (the same place)
            }
            sheet.rows.push_back(r);
        };
        // Rows: at every path point it passes; in the air, every `step` too (the arc curves; down
        // rock the surface is straight from point to point). (A fall so long its rows would be
        // too many: wider apart the further down.)
        const double step = speed * std::max(k_fall_row_time, std::sqrt(2.0 * fell / k_g) / k_fall_rows_free);
        usize next_point = top + 1;
        usize in_air = 0;
        double a = 0.0;
        push(row_at(0.0));
        const double foot_along = at(foot);
        bool whole = false;
        const usize most_rows = 2 * n + 65536; // (never reached: a stop for numbers gone wrong)
        while (sheet.rows.size() < most_rows) {
            while (next_point < n && at(next_point) <= a) ++next_point;
            const FallRow last = sheet.rows.back();
            double to = std::numeric_limits<double>::infinity();
            if (next_point < n) to = at(next_point);
            if (last.air || next_point >= n) to = std::min(to, a + step * (1.0 + static_cast<double>(in_air / 256)));
            const bool ended = to >= most;
            if (ended) to = most;
            FallRow r = row_at(to);
            if (last.air && !r.air && to > last.along) {
                // It came down between the two: a row where the arc meets the surface (halved to).
                double lo = last.along, hi = to;
                for (int k = 0; k < 40; ++k) {
                    const double mid = 0.5 * (lo + hi);
                    usize stretch = 0;
                    double part = 0.0;
                    (arc(mid) > surface(mid, stretch, part) + 1e-4 ? lo : hi) = mid;
                }
                if (hi < to - 1e-9 && hi > last.along + 1e-9) {
                    FallRow landed = row_at(hi);
                    landed.air = false;
                    push(landed);
                    if (hi >= foot_along) {
                        whole = true;
                        break;
                    }
                }
                r = row_at(to);
            }
            if (r.air) ++in_air;
            push(r);
            a = to;
            if (!r.air && a >= foot_along) { // landed, the fall behind it
                whole = true;
                break;
            }
            if (ended) {
                if (r.air) {
                    // The river ends in the air: straight down from its end to its last level.
                    FallRow down = r;
                    down.y = std::min(last_level, r.y);
                    down.air = false;
                    push(down);
                }
                whole = true;
                break;
            }
        }
        // The seconds fallen, row by row: as long as it takes level at the lip's speed, or down at
        // the speed of a free fall from the top, whichever is longer.
        for (usize k = 1; k < sheet.rows.size(); ++k) {
            FallRow& r = sheet.rows[k];
            const FallRow& last = sheet.rows[k - 1];
            const double down = std::max(last.y - r.y, 0.0);
            const double falling = std::sqrt(2.0 * k_g * std::max(top_level - 0.5 * (last.y + r.y), 0.0));
            r.time = last.time + std::max((r.along - last.along) / speed, down / std::max(falling, 1.0));
        }
        // Where the river goes on from: past the fall, and past where its sheet came down (a fall
        // it flew over is none of its own: its water never touched that lip).
        usize next = foot;
        if (whole && sheet.rows.size() >= 2) {
            const FallRow& landed = sheet.rows.back();
            if (landed.along > foot_along) next = std::max(next, std::min(landed.stretch + (landed.part > 0.0 ? 1 : 0), n - 1));
            out.push_back(std::move(sheet));
        }
        top = next;
    }
    return out;
}

double WaterMeshes::near_still(double over) {
    return 1.0 - smooth01((over - k_mouth_near) / (k_mouth_over - k_mouth_near));
}

u32 WaterMeshes::plume_columns(bool swell, double widest) {
    return swell ? 2u * std::clamp<u32>(static_cast<u32>(std::ceil(0.5 * widest / k_plume_fine)), 1u, 8u) : 2u;
}

void WaterMeshes::river_plume(const Plume& plume, const PlumeEnd& a, const PlumeEnd& c,
                              std::vector<render::WaterVertex>& vertices, std::vector<u32>& indices,
                              const std::function<bool(double, double)>& inside) {
    // The river's current spreads out into the still water as a plume: fastest
    // down its middle, fading out over `reach` (k_plume_widths of its width at
    // the mouth, k_plume_least to k_plume_most metres), widening k_plume_fan
    // times as it goes; its sides slow sooner (over k_plume_side widths), so
    // its edges meet the still water without a seam. Where it comes in (its
    // downstream mouth: `churn` 0 at a lake's outlet) the water churns, white
    // by its speed, rising from nothing at the mouth to the most half a width
    // out and fading by k_churn_widths. Three corners across (side, middle,
    // side) at both ends and every k_plume_piece of the reach between (none
    // past it: nothing changes there), so the middle's flow shows as a ridge.
    const double period = static_cast<double>(render::k_water_course_period);
    const double course_a = plume.course + plume.course_way * a.into, course_c = plume.course + plume.course_way * c.into;
    if (plume.course >= 0.0) {
        // Cut where the course wraps (as the river is), so no triangle spans a turn's end and its start.
        const double wrap = period * std::ceil(std::min(course_a, course_c) / period + 1e-9);
        if (wrap < std::max(course_a, course_c) - 1e-6 * period && wrap > std::min(course_a, course_c) + 1e-6 * period) {
            const double t = (wrap - course_a) / (course_c - course_a);
            PlumeEnd m = a;
            m.x = a.x + (c.x - a.x) * t;
            m.z = a.z + (c.z - a.z) * t;
            m.level = a.level + (c.level - a.level) * static_cast<float>(t);
            m.tx = a.tx + (c.tx - a.tx) * t;
            m.tz = a.tz + (c.tz - a.tz) * t;
            m.width = a.width + (c.width - a.width) * t;
            m.into = (wrap - plume.course) / plume.course_way; // (exactly on the wrap from both sides)
            river_plume(plume, a, m, vertices, indices, inside);
            river_plume(plume, m, c, vertices, indices, inside);
            return;
        }
    }
    const double reach = plume.reach;
    const double side_reach = k_plume_side * plume.width;
    const double rise = 0.5 * plume.width;
    const double churn_reach = k_churn_widths * plume.width;
    const double within = std::fabs(std::min(c.into, reach) - std::min(a.into, reach));
    // (Out on a sea it rides the swell: cut k_plume_fine metres fine along and across, so its surface follows
    // the waves as the sea's own mesh does and does not lie on them as a flat sheet.)
    const usize pieces = plume.swell ? std::clamp<usize>(static_cast<usize>(std::ceil(std::fabs(c.into - a.into) / k_plume_fine)), 1, 64)
                                     : std::clamp<usize>(static_cast<usize>(std::ceil(within / (k_plume_piece * reach))), 1, 8);
    const double widest = k_plume_fan * std::max({a.width, c.width, plume.width});
    const u32 columns = plume_columns(plume.swell, widest);
    const double run = std::hypot(c.x - a.x, c.z - a.z);
    const u32 first = static_cast<u32>(vertices.size());
    // (The river's course carried on over the piece, whole turns of it taken off: the pattern repeats each
    // turn, up the river from its first point too. A piece the course wraps in was cut there, above.)
    const bool coursed = plume.course >= 0.0;
    const double turn = coursed ? period * std::floor((0.5 * (course_a + course_c)) / period) : 0.0;
    for (usize k = 0; k <= pieces; ++k) {
        const double t = static_cast<double>(k) / static_cast<double>(pieces);
        const double into = a.into + (c.into - a.into) * t;
        const double x = a.x + (c.x - a.x) * t, z = a.z + (c.z - a.z) * t;
        const float level = a.level + (c.level - a.level) * static_cast<float>(t);
        double tx = a.tx + (c.tx - a.tx) * t, tz = a.tz + (c.tz - a.tz) * t;
        const double tl = std::hypot(tx, tz);
        if (tl > 1e-9) {
            tx /= tl;
            tz /= tl;
        } else if (run > 1e-9) {
            tx = (c.x - a.x) / run;
            tz = (c.z - a.z) / run;
        } else {
            tx = 1.0;
            tz = 0.0;
        }
        const double own_half = 0.5 * std::max(a.width + (c.width - a.width) * t, 0.0);
        // (The pattern's lanes fan with the plume: across it as across the river at its mouth, which the
        // vertex has the room for whatever the fan.)
        const double lane = std::max(own_half, plume.half);
        double half = lane * (1.0 + (k_plume_fan - 1.0) * smooth01(into / reach));
        if (inside && inside(x, z)) {
            // Drawn in to stay inside the still water (a small pool, a narrow
            // arm of a lake): the widest each side reaches that is still in it,
            // never narrower than the river itself. (A corner still out on the
            // river, at its mouth, keeps its width.)
            const auto fits = [&](double h) { return inside(x - tz * h, z + tx * h) && inside(x + tz * h, z - tx * h); };
            if (!fits(half)) {
                double lo = 0.0, hi = half;
                for (int k2 = 0; k2 < 6; ++k2) {
                    const double mid = 0.5 * (lo + hi);
                    (fits(mid) ? lo : hi) = mid;
                }
                half = std::max(lo, own_half);
            }
        }
        const double carry = 1.0 - smooth01(into / reach);
        const double side_carry = 1.0 - smooth01(into / side_reach);
        const double white = smooth01(into / rise) * (1.0 - smooth01((into - rise) / (churn_reach - rise)));
        // (A fall's pool out here: white right across, and gone by the plume's end whatever its own reach.)
        const float pool_white =
            static_cast<float>(plume.pool.white(std::max(into, 0.0)) * std::clamp((reach - into) / (0.25 * reach), 0.0, 1.0));
        // (Its sides: as white as the river's banks at the mouth, none where the still water begins beside
        // them, so the white is a tongue down the middle and nothing ends at the plume's edge; a fall's pool
        // boils right across.)
        const float side_rapids = std::max(plume.rapids * static_cast<float>(side_carry), pool_white);
        const float middle_rapids = std::max({side_rapids, plume.rapids * static_cast<float>(carry), pool_white,
                                              plume.churn * static_cast<float>(white)});
        const float flow_mid = static_cast<float>(plume.speed * carry);
        const float flow_side = static_cast<float>(plume.speed * side_carry);
        // (Over a sea it thins out to nothing at its sides and down its length: the sea's own surf, foam and chop come
        // through. Whole, it lay on them as a slab with straight sides; and whole to its sides at the mouth alone, it
        // cut the surf beside it off in a wedge, PC water_light6. Where the river still comes down to the sea it
        // lies whole: over its level there may be no sea under it, only the bed.)
        const double near_sea = near_still(static_cast<double>(level) - plume.still_level);
        const double left = std::max(1.0 - smooth01(into / std::min(k_plume_thins * plume.width, reach)), static_cast<double>(pool_white));
        const auto put = [&](double ox, double oz, float flow, float rapids, double across, double middle) {
            render::WaterVertex v = vertex(x + ox, level, z + oz, static_cast<float>(tx) * flow, static_cast<float>(tz) * flow);
            v.rapids = rapids;
            v.slope_x = plume.slope_x;
            v.slope_z = plume.slope_z;
            v.look = plume.still; // (the still water's, put on when put together)
            v.swell = plume.swell;
            if (plume.swell) v.thinned = static_cast<float>((1.0 - left * smooth01(2.0 * middle)) * near_sea);
            if (coursed) {
                v.course_along = static_cast<float>(std::clamp(plume.course + plume.course_way * into - turn, 0.0, period));
                v.course_across = static_cast<float>(across);
            }
            vertices.push_back(v);
        };
        // Left to right (two columns: side, middle, side), the middle's flow and white fading out to the sides'.
        for (u32 j = 0; j <= columns; ++j) {
            const double s = static_cast<double>(j) / static_cast<double>(columns);
            const double off = half * (1.0 - 2.0 * s);
            const float m = static_cast<float>(1.0 - std::fabs(1.0 - 2.0 * s));
            put(-tz * off, tx * off, flow_side + (flow_mid - flow_side) * m, side_rapids + (middle_rapids - side_rapids) * m,
                2.0 * lane * s, static_cast<double>(m));
        }
    }
    const u32 stride = columns + 1;
    for (usize k = 0; k < pieces; ++k) {
        const u32 at = first + static_cast<u32>(k) * stride;
        for (u32 s = 0; s < columns; ++s) {
            indices.insert(indices.end(), {at + s, at + stride + s, at + 1 + s, at + 1 + s, at + stride + s, at + stride + 1 + s});
        }
    }
}

render::WaterLook water_look(const world::Water& w) {
    render::WaterLook l;
    l.color = w.color;
    l.absorption = w.absorption;
    l.turbidity = w.turbidity;
    l.waves = world::swell_scale(w); // (0 to 4; a bad number: still, as physics has it)
    l.surf = world::surf_share(w);
    if (w.kind != world::WaterKind::sea) {
        const float t = std::clamp((l.waves - 0.3f) / 0.7f, 0.0f, 1.0f);
        l.caps = w.kind == world::WaterKind::river ? 0.0f : t * t * (3.0f - 2.0f * t);
    }
    l.litter = w.kind == world::WaterKind::sea ? 0.0f : w.litter;
    l.flow = w.kind == world::WaterKind::river ? w.flow : 0.0f;
    l.lilies = w.kind == world::WaterKind::lake ? w.lilies : 0.0f;
    l.level = static_cast<double>(w.level);
    l.tidal = w.kind == world::WaterKind::sea && w.tide > 0.0f;
    l.plankton = w.plankton;
    return l;
}

render::Underwater camera_water(std::span<const world::Water> water, const DVec3& camera, float swell_most,
                                double giants) {
    render::Underwater u;
    // Over every surface (with room for the near plane): none, and no search.
    const double crest = std::isfinite(swell_most) ? std::max(static_cast<double>(swell_most), 0.0) : 0.0;
    double highest = -std::numeric_limits<double>::infinity();
    for (const world::Water& w : water) {
        if (!w.visible) continue;
        if (w.kind == world::WaterKind::river) {
            for (const world::RiverPoint& p : w.path) highest = std::max(highest, static_cast<double>(p.level));
        } else {
            const double lift = w.kind == world::WaterKind::sea ? crest * world::swell_scale(w) + (std::isfinite(giants) ? std::max(giants, 0.0) : 0.0) : 0.0;
            highest = std::max(highest, static_cast<double>(w.level) + lift);
        }
    }
    if (!(camera.y < highest + k_camera_water_margin)) return u;
    std::optional<world::WaterHere> here = world::water_at(water, camera.x, camera.z);
    if (std::isfinite(giants) && giants != 0.0) { // (over a river's mouth or a lake too, where it stands higher)
        for (const world::Water& w : water) {
            if (w.kind != world::WaterKind::sea || !w.visible || (here && !(static_cast<double>(w.level) + giants > static_cast<double>(here->level)))) continue;
            here = world::WaterHere{};
            here->water = &w;
            here->level = w.level;
        }
    }
    if (!here || here->water == nullptr) return u;
    u.on = true;
    u.level = here->level;
    u.look = water_look(*here->water);
    u.swell = here->water->kind == world::WaterKind::sea;
    return u;
}

std::vector<u32> clip_ears(std::span<const world::WaterPoint> given, bool& whole) {
    whole = false;
    std::vector<u32> out;
    // Points on top of the one before dropped first (else their edges, of no
    // length, would touch the shore's next ones and read as crossing).
    std::vector<u32> kept;
    std::vector<world::WaterPoint> points;
    for (usize i = 0; i < given.size(); ++i) {
        if (!points.empty() && given[i] == points.back()) continue;
        kept.push_back(static_cast<u32>(i));
        points.push_back(given[i]);
    }
    while (points.size() > 1 && points.back() == points.front()) {
        points.pop_back();
        kept.pop_back();
    }
    const usize n = points.size();
    if (n < 3) return out;
    const world::WaterPoint& o = points[0];
    // Counter-clockwise (x, z as a right-handed plane: positive area).
    double area = 0.0;
    for (usize i = 0; i < n; ++i) {
        const world::WaterPoint& a = points[i];
        const world::WaterPoint& b = points[(i + 1) % n];
        area += (a.x - o.x) * (b.z - o.z) - (b.x - o.x) * (a.z - o.z);
    }
    if (!(std::fabs(area) > 0.0) || !std::isfinite(area)) return out;
    // In a straight line within this much (a fraction of the shore's size squared).
    const double straight = std::fabs(area) * 1e-12;
    if (world::shore_crosses_itself(points)) return out;
    whole = true;
    // The shore as a ring (counter-clockwise), with which corners turn back.
    std::vector<u32> id(n), prev(n), next(n);
    for (usize k = 0; k < n; ++k) {
        id[k] = static_cast<u32>(area > 0.0 ? k : n - 1 - k);
        prev[k] = static_cast<u32>((k + n - 1) % n);
        next[k] = static_cast<u32>((k + 1) % n);
    }
    const auto at = [&](u32 k) -> const world::WaterPoint& { return points[id[k]]; };
    const auto turn = [&](u32 k) { return cross(o, at(prev[k]), at(k), at(next[k])); };
    std::vector<u8> reflex(n, 0);
    usize reflex_count = 0;
    for (u32 k = 0; k < n; ++k) {
        if (turn(k) < 0.0) {
            reflex[k] = 1;
            ++reflex_count;
        }
    }
    // The corners that turn back filed in a grid over the shore (about one a
    // cell), so an ear looks only at those near it.
    double min_x = points[0].x, max_x = min_x, min_z = points[0].z, max_z = min_z;
    for (const world::WaterPoint& p : points) {
        min_x = std::min(min_x, p.x);
        max_x = std::max(max_x, p.x);
        min_z = std::min(min_z, p.z);
        max_z = std::max(max_z, p.z);
    }
    const i32 side = std::clamp(static_cast<i32>(std::sqrt(static_cast<double>(reflex_count))), 1, 64);
    const double cell_x = std::max((max_x - min_x) / side, 1e-300);
    const double cell_z = std::max((max_z - min_z) / side, 1e-300);
    const auto cell_of = [&](double v, double lo, double size) {
        return std::clamp(static_cast<i32>(std::floor((v - lo) / size)), 0, side - 1);
    };
    std::vector<std::vector<u32>> grid(static_cast<usize>(side) * static_cast<usize>(side));
    for (u32 k = 0; k < n; ++k) {
        if (reflex[k] == 0) continue;
        grid[static_cast<usize>(cell_of(at(k).z, min_z, cell_z)) * static_cast<usize>(side) +
             static_cast<usize>(cell_of(at(k).x, min_x, cell_x))]
            .push_back(k);
    }
    const auto remove = [&](u32 k) {
        reflex[k] = 0;
        next[prev[k]] = next[k];
        prev[next[k]] = prev[k];
        // Its neighbours may stop turning back (never start, in a simple shore).
        for (const u32 m : {prev[k], next[k]}) {
            if (reflex[m] != 0 && turn(m) >= 0.0) reflex[m] = 0;
        }
    };
    out.reserve((n - 2) * 3);
    usize left = n;
    u32 k = 0;
    usize since_ear = 0;
    while (left > 3) {
        if (since_ear > left) {
            whole = false; // no ear found round the whole ring (should not happen once checked simple)
            for (u32& i : out) i = kept[i];
            return out;
        }
        const u32 a = prev[k], c = next[k];
        const double t = turn(k);
        if (std::fabs(t) <= straight) {
            // A point in a straight line (or on top of its neighbour): dropped, no triangle.
            remove(k);
            --left;
            k = c;
            since_ear = 0;
            continue;
        }
        bool ear = t > 0.0;
        if (ear) {
            // No corner that turns back (only those can be inside) within it.
            const world::WaterPoint& pa = at(a);
            const world::WaterPoint& pb = at(k);
            const world::WaterPoint& pc = at(c);
            const i32 x0 = cell_of(std::min({pa.x, pb.x, pc.x}), min_x, cell_x);
            const i32 x1 = cell_of(std::max({pa.x, pb.x, pc.x}), min_x, cell_x);
            const i32 z0 = cell_of(std::min({pa.z, pb.z, pc.z}), min_z, cell_z);
            const i32 z1 = cell_of(std::max({pa.z, pb.z, pc.z}), min_z, cell_z);
            for (i32 gz = z0; gz <= z1 && ear; ++gz) {
                for (i32 gx = x0; gx <= x1 && ear; ++gx) {
                    std::vector<u32>& list = grid[static_cast<usize>(gz) * static_cast<usize>(side) + static_cast<usize>(gx)];
                    usize keep = 0;
                    for (usize r = 0; r < list.size(); ++r) {
                        const u32 q = list[r];
                        if (reflex[q] == 0) continue; // no longer turns back (or gone): dropped
                        list[keep++] = q;
                        if (!ear || q == a || q == c) continue;
                        const world::WaterPoint& p = at(q);
                        if (cross(o, pa, pb, p) >= 0.0 && cross(o, pb, pc, p) >= 0.0 && cross(o, pc, pa, p) >= 0.0) {
                            ear = false;
                        }
                    }
                    list.resize(keep);
                }
            }
        }
        if (ear) {
            out.insert(out.end(), {id[a], id[k], id[c]});
            remove(k);
            --left;
            k = c;
            since_ear = 0;
            continue;
        }
        k = c;
        ++since_ear;
    }
    if (std::fabs(turn(k)) > straight) out.insert(out.end(), {id[prev[k]], id[k], id[next[k]]});
    for (u32& i : out) i = kept[i];
    return out;
}

void WaterMeshes::update(std::span<const world::Water> water, const Ground& ground) {
    const bool changed = !m_built || !std::ranges::equal(water, m_seen, world::same_but_giants) || m_grounded != static_cast<bool>(ground);
    // The ground it was laid by, looked at again a part a frame: dug away or raised since, it is laid anew.
    bool moved = false;
    for (usize k = 0; ground && !changed && !moved && k < std::min(k_looks_again, m_looked.size()); ++k) {
        m_look_next = m_look_next + 1 < m_looked.size() ? m_look_next + 1 : 0;
        const Look& look = m_looked[m_look_next];
        moved = ground(look.x, look.z) != look.height;
    }
    bool lay = changed;
    if (changed || moved) {
        m_grounded = static_cast<bool>(ground);
        m_looked.clear();
        m_look_next = 0;
        Ground looked;
        if (ground) {
            looked = [&](double x, double z) {
                const std::optional<double> height = ground(x, z);
                m_looked.push_back({x, z, height});
                return height;
            };
        }
        std::optional<std::vector<world::Water>> met = meet_still(water, looked), eased;
        const std::span<const world::Water> all = met ? std::span<const world::Water>(*met) : water;
        for (usize i = 0; i < all.size(); ++i) {
            if (all[i].kind != world::WaterKind::river || !all[i].visible || !steps_in_width(all[i].path)) continue;
            std::vector<world::RiverPoint> path = all[i].path;
            if (!ease_widths(path, looked)) continue;
            if (!eased) eased.emplace(all.begin(), all.end());
            (*eased)[i].path = std::move(path);
        }
        lay = changed || met != m_met || eased != m_eased;
        if (lay) {
            m_met = std::move(met);
            m_eased = std::move(eased);
        }
    }
    if (lay) {
        m_seen.assign(water.begin(), water.end());
        m_built = true;
        water = laid();
        std::vector<Body> bodies;
        bodies.reserve(water.size());
        std::vector<u8> taken(m_bodies.size(), 0);
        for (usize i = 0; i < water.size(); ++i) {
            const world::Water& w = water[i];
            const std::vector<u8> still = still_ends(water, w);
            const u64 key = still.empty() ? 0 : still_key(water, w);
            // Kept if its shape is the same as before (where it was, or by
            // name): its look and a lake's level are put on when put together.
            const auto same_shape = [&](const Body& b) {
                return b.water.kind == w.kind && b.water.visible == w.visible && b.water.outline == w.outline &&
                       b.water.path == w.path && b.water.flow == w.flow && b.still == still && b.still_key == key;
            };
            usize kept = taken.size();
            if (i < m_bodies.size() && taken[i] == 0 && same_shape(m_bodies[i])) kept = i;
            for (usize j = 0; kept == taken.size() && j < m_bodies.size(); ++j) {
                if (taken[j] == 0 && m_bodies[j].water.name == w.name && same_shape(m_bodies[j])) kept = j;
            }
            // (The still water at its ends by name: looked up afresh, its look put on when put together.)
            std::string still_name[2];
            if (w.kind == world::WaterKind::river && !still.empty() && !w.path.empty()) {
                for (const bool last : {false, true}) {
                    const world::Water* body = still_at(water, last ? w.path.back() : w.path.front(), last);
                    if (body != nullptr) still_name[last ? 1 : 0] = body->name;
                }
            }
            if (kept != taken.size()) {
                taken[kept] = 1;
                bodies.push_back(std::move(m_bodies[kept]));
                bodies.back().water = w;
                bodies.back().still_name[0] = still_name[0];
                bodies.back().still_name[1] = still_name[1];
                continue;
            }
            Body b;
            b.water = w;
            b.still_name[0] = still_name[0];
            b.still_name[1] = still_name[1];
            b.still = still;
            b.still_key = key;
            if (!w.visible) {
                // Hidden: nothing to cut until shown.
            } else if (w.kind == world::WaterKind::lake) {
                ++m_rebuilds;
                bool whole = true;
                b.indices = clip_ears(w.outline, whole);
                b.broken = !whole; // (crossing, or no area: not drawn)
                if (b.broken) b.indices.clear();
                if (!b.broken) {
                    for (const world::WaterPoint& p : w.outline) b.vertices.push_back(vertex(p.x, w.level, p.z, 0.0f, 0.0f));
                }
            } else if (w.kind == world::WaterKind::river && w.path.size() >= 2) {
                ++m_rebuilds;
                const usize n = w.path.size();
                // The still water each end runs into (its first end's, its last's),
                // and whether a place lies in it: where its plume may run.
                struct Still {
                    const world::Water* body = nullptr;
                    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
                };
                Still ends[2];
                for (const bool last : {false, true}) {
                    Still& e = ends[last ? 1 : 0];
                    e.body = still_at(water, last ? w.path.back() : w.path.front(), last);
                    if (e.body != nullptr && e.body->kind != world::WaterKind::sea &&
                        !world::water_bounds(*e.body, e.x0, e.z0, e.x1, e.z1)) {
                        e.body = nullptr;
                    }
                }
                const auto in_still = [&](const Still& e, double x, double z) {
                    if (e.body == nullptr) return false;
                    if (e.body->kind == world::WaterKind::sea) return true;
                    if (x < e.x0 || x > e.x1 || z < e.z0 || z > e.z1) return false;
                    double nearness = 0.0;
                    return world::water_part_at(*e.body, 0, x, z, nearness).has_value();
                };
                const auto dir = [&](usize from, usize to, double& dx, double& dz) {
                    dx = w.path[to].x - w.path[from].x;
                    dz = w.path[to].z - w.path[from].z;
                    const double len = std::sqrt(dx * dx + dz * dz);
                    if (len > 0.0) {
                        dx /= len;
                        dz /= len;
                    } else {
                        dx = 0.0;
                        dz = 0.0;
                    }
                };
                // Each point's two banks (across, square to its two stretches'
                // directions halved, widened at a bend so each stretch keeps its
                // width, at most doubled at the sharpest), its flow, and how
                // its surface slopes (downstream, over both its stretches).
                struct Bank {
                    double lx, lz, rx, rz;
                    double tx, tz; // downstream
                    float fx, fz;
                    double slope;
                };
                // A stretch's own slope (rise a metre downstream; a waterfall's the steepest).
                const auto stretch_slope = [&](usize a, double& slope) {
                    const double run = std::hypot(w.path[a + 1].x - w.path[a].x, w.path[a + 1].z - w.path[a].z);
                    const double rise = static_cast<double>(w.path[a + 1].level) - w.path[a].level;
                    if (run > 1e-6) {
                        slope = std::clamp(rise / run, -k_slope_most, k_slope_most);
                        return true;
                    }
                    slope = rise > 0.0 ? k_slope_most : (rise < 0.0 ? -k_slope_most : 0.0);
                    return false; // (no run: no way along it)
                };
                // (A river wholly in a lake: still all along.)
                const bool all_still = !still.empty() && std::ranges::all_of(still, [](u8 v) { return v != 0; });
                std::vector<Bank> banks(n);
                for (usize p = 0; p < n; ++p) {
                    double ix = 0.0, iz = 0.0, ox = 0.0, oz = 0.0;
                    if (p > 0) dir(p - 1, p, ix, iz);
                    if (p + 1 < n) dir(p, p + 1, ox, oz);
                    double tx = ix + ox, tz = iz + oz;
                    double len = std::sqrt(tx * tx + tz * tz);
                    if (!(len > 1e-9)) {
                        tx = ox != 0.0 || oz != 0.0 ? ox : (ix != 0.0 || iz != 0.0 ? ix : 1.0);
                        tz = ox != 0.0 || oz != 0.0 ? oz : (ix != 0.0 || iz != 0.0 ? iz : 0.0);
                        len = std::sqrt(tx * tx + tz * tz);
                    }
                    tx /= len;
                    tz /= len;
                    const bool out_known = ox != 0.0 || oz != 0.0;
                    const bool in_known = ix != 0.0 || iz != 0.0;
                    const double along = out_known ? tx * ox + tz * oz : (in_known ? tx * ix + tz * iz : 1.0);
                    const double widen = 1.0 / std::max(along, 0.5);
                    const world::RiverPoint& rp = w.path[p];
                    const double half = 0.5 * std::max(rp.width, 0.0f) * widen;
                    // The point's slope: its stretches' own, averaged (a waterfall
                    // beside it, of no run, set on that stretch's corners below).
                    double sum = 0.0;
                    int stretches = 0;
                    for (const usize a : {p > 0 ? p - 1 : n, p + 1 < n ? p : n}) {
                        double s = 0.0;
                        if (a < n && stretch_slope(a, s)) {
                            sum += s;
                            ++stretches;
                        }
                    }
                    const double slope = stretches > 0 ? sum / stretches : 0.0;
                    const float flow = all_still ? 0.0f : w.flow;
                    banks[p] = {rp.x - tz * half, rp.z + tx * half, rp.x + tz * half, rp.z - tx * half, tx, tz,
                                static_cast<float>(tx) * flow, static_cast<float>(tz) * flow, slope};
                }
                // How white each stretch runs: where its surface falls steeply (a
                // waterfall all white).
                std::vector<float> stretch_rapids(n > 0 ? n - 1 : 0);
                for (usize p = 0; p + 1 < n; ++p) {
                    const world::RiverPoint& a = w.path[p];
                    const world::RiverPoint& c = w.path[p + 1];
                    const double run = std::hypot(c.x - a.x, c.z - a.z);
                    const double drop = std::fabs(static_cast<double>(c.level) - a.level);
                    const double fall = drop > 0.0 ? (run > 1e-6 ? drop / run : k_slope_most) : 0.0;
                    stretch_rapids[p] =
                        static_cast<float>(std::clamp((fall - k_rapids_from) / (k_rapids_full - k_rapids_from), 0.0, 1.0));
                }
                // A low step on a broad river breaks its surface here and there, not from bank to bank: white over a
                // few metres of a river 24 m wide was a square patch (PC water_place7). So the white of a rapid
                // shorter than half the river's width is less, the shorter the less (one that comes down a metre
                // keeps it: Thinning, below, draws that one out). Never none: what is steep stays so for the rest.
                {
                    const std::vector<float> as_steep = stretch_rapids;
                    for (usize q = 0; q + 1 < n; ++q) {
                        const double white = static_cast<double>(as_steep[q]);
                        const double width = 0.5 * (static_cast<double>(w.path[q].width) + static_cast<double>(w.path[q + 1].width));
                        const double broad = std::clamp((width - k_white_broad_from) / k_white_broad_whole, 0.0, 1.0);
                        if (!(white > 0.0) || !(broad > 0.0)) continue;
                        const double long_enough = 0.5 * width;
                        double run = 0.0, drop = 0.0;
                        // (Its neighbours count as far as they are about as white: by degrees, or a point moved a
                        // little in height would switch the white on. False: it ends here.)
                        const auto add = [&](usize p) {
                            const double along = std::hypot(w.path[p + 1].x - w.path[p].x, w.path[p + 1].z - w.path[p].z);
                            const double down = std::fabs(static_cast<double>(w.path[p + 1].level) - static_cast<double>(w.path[p].level));
                            if (!(along > 1e-6) && down == 0.0) return true; // (a point given twice)
                            const double like = std::clamp((static_cast<double>(as_steep[p]) / white - 0.25) * 2.0, 0.0, 1.0);
                            const double share = like * like * (3.0 - 2.0 * like);
                            run += share * along;
                            drop += share * down;
                            return share > 0.0 && run < long_enough && drop < 1.0;
                        };
                        bool more = add(q);
                        for (usize p = q; more && p > 0;) more = add(--p);
                        more = run < long_enough && drop < 1.0;
                        for (usize p = q + 1; more && p + 1 < n; ++p) more = add(p);
                        const double low = 1.0 - std::clamp((drop - 0.5) / 0.5, 0.0, 1.0);
                        const double lost = broad * low * (1.0 - std::clamp(run / long_enough, k_white_short_least, 1.0));
                        stretch_rapids[q] = static_cast<float>(white * (1.0 - lost));
                    }
                }
                // What the white water above each point has come down by (its stretches one after another), and
                // that below it: a brook's step churns the pool under it a little way, a long rapid a long way.
                std::vector<double> rapid_above(n, 0.0), rapid_below(n, 0.0);
                const auto rapid_drop = [&](usize q) {
                    return stretch_rapids[q] > 0.0f ? std::fabs(static_cast<double>(w.path[q].level) - w.path[q + 1].level) : 0.0;
                };
                for (usize q = 1; q < n; ++q) rapid_above[q] = stretch_rapids[q - 1] > 0.0f ? rapid_above[q - 1] + rapid_drop(q - 1) : 0.0;
                for (usize q = n > 0 ? n - 1 : 0; q-- > 0;) rapid_below[q] = stretch_rapids[q] > 0.0f ? rapid_below[q + 1] + rapid_drop(q) : 0.0;
                // Below each fall (fall_sheets), its plunge pool, measured from the fall's foot along the
                // river: all white where the sheet lands and boils (as far as it is thrown, and k_plunge_boil
                // of its width on, 2 m at least); thinning to k_plunge_patchy over k_plunge times its drop (a
                // width, 4 m at least: a foot thinned to calm in a width looked thin, PC 12-17); then patches
                // of foam carried on down the river, fewer and fewer, for k_plunge_trail times as far again
                // (real falls trail foam far downstream; ended at the pool, the river below ran bare).
                // (As many as k_pools_most at a point, the whitest there: a small fall below a great one
                // never ends the great one's trail.)
                std::vector<std::vector<Pool>> pools(n);
                // How far down the river each point is (along its path).
                std::vector<double> course(n, 0.0);
                for (usize q = 0; q + 1 < n; ++q)
                    course[q + 1] = course[q] + std::hypot(w.path[q + 1].x - w.path[q].x, w.path[q + 1].z - w.path[q].z);
                // The falls themselves (their top and foot points), and the stretches they are made of:
                // drawn as sheets thrown off their lips (below), not as the river's flat stretches.
                const std::vector<FallSheet> falls =
                    fall_sheets(w, ends[1].body != nullptr, ends[1].body != nullptr ? static_cast<double>(ends[1].body->level) : 0.0);
                std::vector<u8> in_fall(n, 0);
                for (const FallSheet& f : falls) {
                    for (usize q = f.top; q < f.foot; ++q) in_fall[q] = 1;
                }
                for (const FallSheet& f : falls) {
                    if (f.rows.empty() || f.foot >= n) continue;
                    const double fell = f.rows.front().y - f.rows.back().y;
                    if (!(fell >= k_plunge_least)) continue;
                    double face = 0.0; // (its run along, top to foot)
                    for (usize q = f.top; q < f.foot; ++q)
                        face += std::hypot(w.path[q + 1].x - w.path[q].x, w.path[q + 1].z - w.path[q].z);
                    const double width = static_cast<double>(w.path[f.foot].width);
                    Pool pool;
                    pool.flat = std::max(f.rows.back().along - face, 0.0) + std::max(k_plunge_boil * width, 2.0);
                    pool.reach = std::max({4.0, width, k_plunge * fell});
                    pool.trail = k_plunge_trail * pool.reach;
                    if (!std::isfinite(pool.flat + pool.reach + pool.trail)) continue;
                    for (usize q = f.foot; q < n && pool.from < pool.flat + pool.reach + pool.trail; ++q) {
                        std::vector<Pool>& here = pools[q];
                        if (here.size() < k_pools_most) {
                            here.push_back(pool);
                        } else {
                            const auto least = std::min_element(here.begin(), here.end(), [](const Pool& x, const Pool& y) {
                                return x.white(0.0) < y.white(0.0);
                            });
                            if (pool.white(0.0) > least->white(0.0)) *least = pool;
                        }
                        if (q + 1 < n) pool.from += std::hypot(w.path[q + 1].x - w.path[q].x, w.path[q + 1].z - w.path[q].z);
                    }
                }
                // Across a broad river the white of a rapid of some height thins out over a length to match (a share
                // of its width, with how far it came down), above it half as far: thinned over its drop alone, 3 m
                // below one of 1 m, a river 24 m wide had a white patch with a straight edge (PC water_place6). Kept
                // by stretch like the pools, over as many as it reaches; not past a whiter one (its own reaches
                // further), nor over a fall.
                struct Thinning {
                    double from, length; // metres down the river where it is `white`, and on to where it is none (under 0: up it)
                    float white;
                    double at(double s) const { return static_cast<double>(white) * std::clamp(1.0 - (s - from) / length, 0.0, 1.0); }
                };
                std::vector<std::vector<Thinning>> thinning(n);
                const auto drop_of = [&](usize q) { return static_cast<double>(w.path[q].level) - static_cast<double>(w.path[q + 1].level); };
                const auto run_at = [&](usize q) { return course[q + 1] - course[q]; };
                const auto no_run = [&](usize q) { return !(run_at(q) > 1e-6) && drop_of(q) == 0.0; }; // (a point given twice)
                for (usize q = 0; q + 1 < n; ++q) {
                    if (!(stretch_rapids[q] > 0.0f) || in_fall[q] != 0 || !(drop_of(q) > 0.0)) continue;
                    const float white = stretch_rapids[q];
                    // How far it has come down as one rapid with those before it (after it): as far as they are about
                    // as white (by degrees, as above), so that small steps joined by water a little steep do not add up to
                    // a great one.
                    struct Fell {
                        double drop, run;
                    };
                    const auto fell = [&](usize e, bool above) {
                        double drop = drop_of(q), run = run_at(q);
                        const double enough = std::max(1.0, static_cast<double>(w.path[e].width) / k_white_carried);
                        for (usize p = q; drop < enough;) {
                            if (above ? p == 0 : p + 2 >= n) break;
                            p = above ? p - 1 : p + 1;
                            if (no_run(p)) continue;
                            if (in_fall[p] != 0 || !(drop_of(p) > 0.0)) break;
                            const double like = std::clamp((static_cast<double>(stretch_rapids[p] / white) - 0.25) * 2.0, 0.0, 1.0);
                            const double part = like * like * (3.0 - 2.0 * like);
                            if (!(part > 0.0)) break;
                            drop += part * drop_of(p);
                            run += part * run_at(p);
                        }
                        return Fell{drop, run};
                    };
                    const auto length_at = [&](usize e, const Fell& is, double by_drop, double share) {
                        const double over = static_cast<double>(w.path[e].width) - k_white_broad_from;
                        if (!(over > 0.0)) return 0.0;
                        const double broad = k_white_broad * over;
                        const double length = broad + std::max(by_drop - broad, 0.0) * std::clamp(over / k_white_broad_whole, 0.0, 1.0);
                        // (One that came down less than a metre, as far as it did: over half its own length each way at most.
                        // Over its drop alone its patches, 16 m long, were all cut off at one line across the river, PC
                        // water_place12. A short step stays one: no white stairs.)
                        const double low = std::min(0.5 * is.run, share * length);
                        return std::min(low + (share * length - low) * std::clamp((is.drop - 0.5) / 0.5, 0.0, 1.0), k_white_broad_most);
                    };
                    const auto next_calmer = [&](usize p) { return in_fall[p] == 0 && !(stretch_rapids[p] >= white); };
                    if (q + 2 < n && next_calmer(q + 1)) {
                        const Fell is = fell(q + 1, true);
                        const double by_drop = std::min(std::max(4.0, static_cast<double>(w.path[q + 1].width)), std::max(k_white_carried * is.drop, 0.5));
                        const Thinning down{course[q + 1], length_at(q + 1, is, by_drop, 1.0), white};
                        // (No further than its own fade goes in the stretch below: nothing to add.)
                        if (down.length > std::min(by_drop, 0.5 * run_at(q + 1)) + 1e-6)
                            for (usize p = q + 1; p + 1 < n && next_calmer(p) && course[p] < down.from + down.length; ++p) thinning[p].push_back(down);
                    }
                    if (q > 0 && next_calmer(q - 1)) {
                        const Thinning up{course[q], -length_at(q, fell(q, false), 0.0, 0.5), white};
                        if (-up.length > std::min(std::clamp(rapid_below[q], 0.2, k_white_gathers), 0.5 * run_at(q - 1)) + 1e-6)
                            for (usize p = q; p-- > 0 && next_calmer(p) && course[p + 1] > up.from + up.length;) thinning[p].push_back(up);
                    }
                }
                // At a point, the whiter of the stretches either side: a stretch
                // calmer than its neighbour fades from that white to its own over
                // its point's width (4 m at least, half its run at most), so the
                // white thins out below rapids and gathers just above them instead of
                // starting at a line across the river. A rapid stays all white.
                const auto point_rapids = [&](usize q) {
                    float most = 0.0f;
                    if (q > 0) most = std::max(most, stretch_rapids[q - 1]);
                    if (q + 1 < n) most = std::max(most, stretch_rapids[q]);
                    return most;
                };
                const auto lerp_bank = [](const Bank& a, const Bank& c, double t) {
                    const auto l = [t](double x, double y) { return x + (y - x) * t; };
                    const auto lf = [t](float x, float y) { return x + (y - x) * static_cast<float>(t); };
                    return Bank{l(a.lx, c.lx), l(a.lz, c.lz), l(a.rx, c.rx), l(a.rz, c.rz), l(a.tx, c.tx), l(a.tz, c.tz),
                                lf(a.fx, c.fx), lf(a.fz, c.fz), l(a.slope, c.slope)};
                };
                // The river's mouths (water plan W4c): where it runs on into a lake or
                // the sea (`still`), the mouth is the last point that runs (at its
                // first end, the first; below a fall into the water, the fall's
                // foot: the fall is drawn as one), and each point out in the still
                // water lies `into` metres along the river from it (-1: not out there).
                std::vector<double> into(n, -1.0);
                usize mouth_at[2] = {n, n}; // its first end's mouth, its last end's (n: none)
                if (!still.empty() && !all_still) {
                    usize front = 0, back = 0;
                    while (front < n && still[front] != 0) ++front;
                    while (back < n - front && still[n - 1 - back] != 0) ++back;
                    const auto steep = [&](usize q) { return stretch_rapids[q] > 0.0f; }; // (stretch q to q + 1)
                    if (front > 0) {
                        usize m = front;
                        while (m > 0 && steep(m - 1)) --m;
                        mouth_at[0] = m;
                        double d = 0.0;
                        into[m] = 0.0;
                        for (usize p = m; p-- > 0;) {
                            d += std::hypot(w.path[p + 1].x - w.path[p].x, w.path[p + 1].z - w.path[p].z);
                            into[p] = d;
                        }
                    }
                    if (back > 0) {
                        usize m = n - 1 - back;
                        while (m + 1 < n && steep(m)) ++m;
                        mouth_at[1] = m;
                        double d = 0.0;
                        into[m] = 0.0;
                        for (usize p = m + 1; p < n; ++p) {
                            d += std::hypot(w.path[p].x - w.path[p - 1].x, w.path[p].z - w.path[p - 1].z);
                            into[p] = d;
                        }
                    }
                }
                // Each mouth's plume: its reach, the width it starts at (its banks
                // there, widened at a bend), how white the river comes in.
                // How far out each end's plume may reach (-1: its own reach): no
                // further than the still water goes straight on past the river's end,
                // so its current fades to nothing at the far shore, not at a line.
                double room[2] = {-1.0, -1.0};
                const auto plume_at = [&](usize mouth, bool downstream) {
                    const world::RiverPoint& m = w.path[mouth];
                    Plume pl;
                    pl.width = std::max(static_cast<double>(m.width), 0.5);
                    pl.reach = std::clamp(k_plume_widths * pl.width, k_plume_least, k_plume_most);
                    const double limit = room[downstream ? 1 : 0];
                    if (limit >= 0.0) pl.reach = std::max(std::min(pl.reach, limit), 1.0);
                    pl.half = 0.5 * std::hypot(banks[mouth].lx - banks[mouth].rx, banks[mouth].lz - banks[mouth].rz);
                    pl.speed = std::max(w.flow, 0.0f);
                    pl.churn = downstream ? std::min(k_churn_most, pl.speed * k_churn_per_speed) : 0.0f;
                    pl.rapids = point_rapids(mouth);
                    // (And what a rapid not far off still leaves white there, or it stopped at a line across the mouth.)
                    if (downstream ? mouth > 0 : mouth + 1 < n)
                        for (const Thinning& thin : thinning[downstream ? mouth - 1 : mouth])
                            pl.rapids = std::max(pl.rapids, static_cast<float>(thin.at(course[mouth])));
                    pl.course = std::fmod(course[mouth], static_cast<double>(render::k_water_course_period));
                    pl.course_way = downstream ? 1.0 : -1.0;
                    const Still& lies = ends[downstream ? 1 : 0];
                    pl.still = lies.body != nullptr ? (downstream ? 2u : 1u) : 0u;
                    pl.swell = lies.body != nullptr && lies.body->kind == world::WaterKind::sea;
                    pl.still_level = lies.body != nullptr ? static_cast<double>(lies.body->level) : m.level;
                    // (A fall that comes down at the mouth, or just above it: its pool goes on out over the still water.)
                    if (downstream)
                        for (const Pool& pool : pools[mouth])
                            if (pool.white(0.0) > pl.pool.white(0.0)) pl.pool = pool;
                    return pl;
                };
                const auto plume_end = [&](usize q) {
                    const world::RiverPoint& rp = w.path[q];
                    return PlumeEnd{rp.x, rp.z, rp.level, std::max(static_cast<double>(rp.width), 0.0), banks[q].tx,
                                    banks[q].tz, into[q]};
                };
                // Past the river's end out in still water, the plume runs on straight
                // to its reach (a river that ends a few metres into a lake, as the
                // recipe's do, would else end its current at a line), but only as far
                // as that water goes: past its shore, over ground or a pool's wall, it
                // would lie as a sheet on the land or in the air. Stepped out half a
                // width at a time, the last step halved down to where the shore is.
                const auto room_past = [&](usize end, usize mouth, bool downstream) {
                    const Still& e = ends[downstream ? 1 : 0];
                    const Plume pl = plume_at(mouth, downstream);
                    if (!(into[end] < pl.reach)) return;
                    const PlumeEnd from = plume_end(end);
                    const double way = downstream ? 1.0 : -1.0;
                    const double most = pl.reach - into[end];
                    const auto in = [&](double d) { return in_still(e, from.x + way * from.tx * d, from.z + way * from.tz * d); };
                    const double step = std::clamp(0.5 * pl.width, 1.0, 8.0);
                    double more = 0.0;
                    while (more < most) {
                        const double next = std::min(more + step, most);
                        if (!in(next)) {
                            double lo = more, hi = next;
                            for (int k = 0; k < 6; ++k) {
                                const double mid = 0.5 * (lo + hi);
                                (in(mid) ? lo : hi) = mid;
                            }
                            more = lo;
                            room[downstream ? 1 : 0] = into[end] + more;
                            return;
                        }
                        more = next;
                    }
                };
                const auto tail = [&](usize end, usize mouth, bool downstream) {
                    const Plume pl = plume_at(mouth, downstream);
                    if (!(into[end] < pl.reach)) return;
                    const PlumeEnd from = plume_end(end);
                    const double way = downstream ? 1.0 : -1.0;
                    const double more = pl.reach - into[end];
                    PlumeEnd to = from;
                    to.x += way * from.tx * more;
                    to.z += way * from.tz * more;
                    to.into = pl.reach;
                    const Still& e = ends[downstream ? 1 : 0];
                    const auto inside = [&](double x, double z) { return in_still(e, x, z); };
                    if (downstream) {
                        river_plume(pl, from, to, b.vertices, b.indices, inside);
                    } else {
                        river_plume(pl, to, from, b.vertices, b.indices, inside);
                    }
                };
                if (mouth_at[0] < n) room_past(0, mouth_at[0], false);
                if (mouth_at[1] < n) room_past(n - 1, mouth_at[1], true);
                if (mouth_at[0] < n) tail(0, mouth_at[0], false);
                if (mouth_at[1] < n) tail(n - 1, mouth_at[1], true);
                // The river itself ends in no line across at a mouth: over its last stretch it thins out over the
                // same surface with the still water's look and swell, drawn under it (`thins`: metres up it from the
                // mouth, k_mouth_widths widths or k_mouth_most, as far as it runs no higher than k_mouth_rise over
                // the mouth, no fall and no other mouth in it). Its colour, foam and waves are its own and the still
                // water's theirs: side by side they met in a hard line, PC water_light6, water_mouth1.
                double thins[2] = {0.0, 0.0};
                for (const bool downstream : {false, true}) {
                    const usize mouth = mouth_at[downstream ? 1 : 0], other = mouth_at[downstream ? 0 : 1];
                    if (!(mouth < n) || ends[downstream ? 1 : 0].body == nullptr) continue;
                    double most = std::clamp(k_mouth_widths * static_cast<double>(w.path[mouth].width), 2.0, k_mouth_most);
                    if (other < n) most = std::min(most, 0.5 * std::fabs(course[mouth] - course[other]));
                    double up = 0.0;
                    for (usize q = mouth; up < most && (downstream ? q > 0 : q + 1 < n);) {
                        const usize next = downstream ? q - 1 : q + 1, stretch = downstream ? q - 1 : q;
                        const double run = std::fabs(course[next] - course[q]);
                        double slope = 0.0;
                        if (in_fall[stretch] != 0 || (!stretch_slope(stretch, slope) && slope != 0.0)) break;
                        const double from = std::fabs(static_cast<double>(w.path[q].level) - w.path[mouth].level);
                        const double to = std::fabs(static_cast<double>(w.path[next].level) - w.path[mouth].level);
                        double part = run > 1e-6 ? std::min((most - up) / run, 1.0) : 1.0;
                        if (to > k_mouth_rise) part = std::min(part, std::clamp((k_mouth_rise - from) / std::max(to - from, 1e-6), 0.0, 1.0));
                        up += run * part;
                        if (part < 1.0) break;
                        q = next;
                    }
                    thins[downstream ? 1 : 0] = up;
                }
                // (How far it has thinned, `along` metres down the river's own course.)
                const auto thinned_at = [&](double along) {
                    double most = 0.0;
                    if (thins[0] > 1e-3) most = std::max(most, smooth01(1.0 - (along - course[mouth_at[0]]) / thins[0]));
                    if (thins[1] > 1e-3) most = std::max(most, smooth01(1.0 - (course[mouth_at[1]] - along) / thins[1]));
                    return most;
                };
                // Where it drops a step its lip does not lie straight across: the water holds on further down its
                // middle than at its banks, here more and there less (`bow`: metres at most at each point). Drawn
                // from bank to bank in one line each step was a ruler's edge across a wide river, PC water_mouth2.
                // Only ever down the river, over a bed that lies lower: never under it. None at a fall's lip or
                // foot, at a mouth or out past it, and no row comes past the next.
                std::vector<double> bow(n, 0.0);
                for (usize q = 0; q + 1 < n; ++q) {
                    const double run = course[q + 1] - course[q], drop = static_cast<double>(w.path[q].level) - w.path[q + 1].level;
                    if (!(run > 1e-3) || !(run <= k_bow_step) || !(drop >= k_bow_drop) || !(drop >= k_bow_slope * run)) continue;
                    for (const usize e : {q, q + 1}) bow[e] = std::min(k_bow_share * static_cast<double>(w.path[e].width), k_bow_most);
                }
                for (usize q = 0; q < n; ++q) {
                    const bool fall = (q > 0 && in_fall[q - 1] != 0) || (q + 1 < n && in_fall[q] != 0);
                    const bool sheer = (q > 0 && !(course[q] - course[q - 1] > 1e-6)) || (q + 1 < n && !(course[q + 1] - course[q] > 1e-6));
                    if (fall || sheer || into[q] >= 0.0 || q == 0 || q + 1 == n) bow[q] = 0.0;
                }
                for (usize q = n - 1; q-- > 0;) bow[q] = std::min(bow[q], bow[q + 1] + k_bow_gather * (course[q + 1] - course[q]));
                // (As many columns across all of it, so that rows meet corner to corner; one where nothing bows.)
                double widest = 0.0;
                for (const world::RiverPoint& q : w.path) widest = std::max(widest, static_cast<double>(q.width));
                // (Fewer on a river of very many points, k_bow_corners all told: the scene's water has one budget.)
                const u32 afford = static_cast<u32>(std::clamp<usize>(k_bow_corners / n / 2, 1, 8)) * 2u;
                u32 bow_columns = std::min(2u * std::clamp<u32>(static_cast<u32>(std::ceil(0.5 * widest / k_bow_column)), 1u, 6u), afford);
                // (At a sea's mouth as many as its plume there, whose swell it rides. Too many for all of a long river:
                // then that stretch alone, and none of it bows.)
                u32 mouth_columns = bow_columns;
                for (const usize end : {usize{0}, usize{1}}) {
                    if (thins[end] > 1e-3 && ends[end].body->kind == world::WaterKind::sea)
                        mouth_columns = plume_columns(true, k_plume_fan * std::max(static_cast<double>(w.path[mouth_at[end]].width), 0.5));
                }
                const auto thins_in = [&](usize q, usize end) { // (stretch q)
                    if (!(thins[end] > 1e-3)) return false;
                    const double mouth = course[mouth_at[end]];
                    return end == 0 ? course[q] < mouth + thins[end] && course[q + 1] > mouth
                                    : course[q + 1] > mouth - thins[end] && course[q] < mouth;
                };
                if (mouth_columns <= afford) {
                    bow_columns = mouth_columns;
                } else {
                    for (usize q = 0; q + 1 < n; ++q)
                        if (thins_in(q, 0) || thins_in(q, 1)) bow[q] = bow[q + 1] = 0.0;
                    for (usize q = n - 1; q-- > 0;) bow[q] = std::min(bow[q], bow[q + 1] + k_bow_gather * (course[q + 1] - course[q]));
                }
                // Each stretch its own corners (its slope its own where it is a
                // waterfall): two across at each end, and where its white fades,
                // two more a fade's length in. Out in a lake or the sea from a
                // mouth, the river's plume instead (river_plume).
                // (What is the still water's own, the plumes and what lies under the river where it thins out, is drawn
                // before any of the river: a later stretch's, riding its swell, else stood over the end of the stretch
                // before it, a grey patch with a sharp edge up from the sea, PC water_mouth4.)
                std::vector<u32> first_drawn;
                const usize river_from = b.indices.size();
                for (usize p = 0; p + 1 < n; ++p) {
                    if (in_fall[p] != 0) continue; // (its fall's sheet, below)
                    // (The one stretch between two mouths has both its ends at 0 and runs.)
                    const bool between = p == mouth_at[0] && p + 1 == mouth_at[1];
                    if (into[p] >= 0.0 && into[p + 1] >= 0.0 && !between) {
                        const bool downstream = mouth_at[1] < n && p >= mouth_at[1];
                        const Still& e = ends[downstream ? 1 : 0];
                        river_plume(plume_at(downstream ? mouth_at[1] : mouth_at[0], downstream), plume_end(p),
                                    plume_end(p + 1), b.vertices, first_drawn,
                                    [&](double x, double z) { return in_still(e, x, z); });
                        continue;
                    }
                    double own = 0.0;
                    const bool sheer = !stretch_slope(p, own) && own != 0.0; // a waterfall: its own, the steepest
                    const double run = std::hypot(w.path[p + 1].x - w.path[p].x, w.path[p + 1].z - w.path[p].z);
                    const float mine = stretch_rapids[p];
                    struct Across {
                        double t;    // along the stretch, 0 to 1
                        float rapids;
                        bool wrap = false; // the river's course wraps here: corners either side of it
                    };
                    std::vector<Across> cuts{{0.0, sheer ? mine : point_rapids(p)}};
                    // (Gathering above a drop within k_white_gathers: water comes to a lip smooth and glassy,
                    // and is white from there on down.)
                    const auto fade_t = [&](usize q, bool gathers) {
                        const double fade = gathers ? std::clamp(rapid_below[q], 0.2, k_white_gathers)
                                                    : std::min(std::max(4.0, static_cast<double>(w.path[q].width)), std::max(k_white_carried * rapid_above[q], 0.5));
                        return run > 1e-6 ? std::min(fade, 0.5 * run) / run : 0.0;
                    };
                    if (!sheer && cuts[0].rapids != mine) cuts.push_back({fade_t(p, false), mine});
                    const float last = sheer ? mine : point_rapids(p + 1);
                    if (!sheer && last != mine) {
                        const double t = 1.0 - fade_t(p + 1, true);
                        if (t > cuts.back().t) {
                            cuts.push_back({t, mine});
                        } else {
                            cuts.back().rapids = mine; // (a short stretch: its middle its own)
                        }
                    }
                    if (cuts.back().t < 1.0) cuts.push_back({1.0, last});
                    // Below a fall, its plunge pool's white over all it reaches (a cut wherever its fade
                    // turns: where the boil ends, where the patches begin, where they end).
                    if (!sheer && !pools[p].empty() && run > 1e-6) {
                        for (const Pool& pool : pools[p]) {
                            for (const double turn : {pool.flat, pool.flat + pool.reach, pool.flat + pool.reach + pool.trail}) {
                                const double t = (turn - pool.from) / run;
                                if (!(t > 1e-6 && t < 1.0 - 1e-6)) continue;
                                usize k = 1;
                                while (k < cuts.size() && cuts[k].t < t) ++k;
                                const Across& a = cuts[k - 1];
                                const Across& c = cuts[std::min(k, cuts.size() - 1)];
                                const double f = c.t > a.t ? (t - a.t) / (c.t - a.t) : 0.0;
                                if (t > a.t + 1e-6 && t < c.t - 1e-6)
                                    cuts.insert(cuts.begin() + static_cast<std::ptrdiff_t>(k),
                                                {t, a.rapids + (c.rapids - a.rapids) * static_cast<float>(f)});
                            }
                        }
                        for (Across& c : cuts)
                            for (const Pool& pool : pools[p]) c.rapids = std::max(c.rapids, static_cast<float>(pool.white(run * c.t)));
                    }
                    // (A cut where each thinning ends, where it is down to the stretch's own white, and where two cross:
                    // one down from a rapid above, one up to a rapid below, whose pool is clearest between them.)
                    if (!sheer && !thinning[p].empty()) {
                        const auto cut_down = [&](double s) {
                            if (!(run > 1e-6)) return;
                            const double t = (s - course[p]) / run;
                            if (!(t > 1e-6 && t < 1.0 - 1e-6)) return;
                            usize k = 1;
                            while (k < cuts.size() && cuts[k].t < t) ++k;
                            if (k >= cuts.size() || t - cuts[k - 1].t < 1e-6 || cuts[k].t - t < 1e-6) return;
                            const Across a = cuts[k - 1], c = cuts[k];
                            cuts.insert(cuts.begin() + static_cast<std::ptrdiff_t>(k),
                                        {t, a.rapids + (c.rapids - a.rapids) * static_cast<float>((t - a.t) / (c.t - a.t))});
                        };
                        for (const Thinning& thin : thinning[p]) {
                            cut_down(thin.from + thin.length);
                            if (mine > 0.0f) cut_down(thin.from + thin.length * (1.0 - static_cast<double>(mine) / static_cast<double>(thin.white)));
                            for (const Thinning& other : thinning[p]) {
                                if (&other >= &thin || (other.length > 0.0) == (thin.length > 0.0)) continue;
                                const double a = static_cast<double>(thin.white) / thin.length, c = static_cast<double>(other.white) / other.length;
                                cut_down((static_cast<double>(thin.white) - static_cast<double>(other.white) + a * thin.from - c * other.from) / (a - c));
                            }
                        }
                        for (Across& c : cuts)
                            for (const Thinning& thin : thinning[p]) c.rapids = std::max(c.rapids, static_cast<float>(thin.at(course[p] + run * c.t)));
                    }
                    // Its surface slopes as it falls, turning near its ends alone to what the next one does: a pool
                    // between two steps lies level (its ends' averages all along it lit it as a slope, and white).
                    const double turns_in = std::min(k_slope_turns, run / 3.0);
                    if (!sheer && run > 1e-6) {
                        const auto cut_at = [&](double t) {
                            usize k = 1;
                            while (k < cuts.size() && cuts[k].t < t) ++k;
                            if (k >= cuts.size() || t - cuts[k - 1].t < 1e-6 || cuts[k].t - t < 1e-6) return;
                            const Across a = cuts[k - 1], c = cuts[k];
                            cuts.insert(cuts.begin() + static_cast<std::ptrdiff_t>(k),
                                        {t, a.rapids + (c.rapids - a.rapids) * static_cast<float>((t - a.t) / (c.t - a.t))});
                        };
                        if (std::fabs(banks[p].slope - own) > k_slope_same) cut_at(turns_in / run);
                        if (std::fabs(banks[p + 1].slope - own) > k_slope_same) cut_at(1.0 - turns_in / run);
                    }
                    // (Where it thins out toward a mouth: a cut at each quarter of that, and every k_plume_fine over a
                    // sea, whose swell its surface follows.)
                    if (!sheer && run > 1e-6) {
                        for (const usize end : {usize{0}, usize{1}}) {
                            if (!(thins[end] > 1e-3)) continue;
                            const bool sea = ends[end].body->kind == world::WaterKind::sea;
                            const int parts = sea ? std::clamp(static_cast<int>(std::ceil(thins[end] / k_plume_fine)), 4, 20) : 4;
                            for (int part = 1; part <= parts; ++part) {
                                const double off = thins[end] * part / parts;
                                const double t = ((end == 0 ? course[mouth_at[0]] + off : course[mouth_at[1]] - off) - course[p]) / run;
                                if (!(t > 1e-6 && t < 1.0 - 1e-6)) continue;
                                usize k = 1;
                                while (k < cuts.size() && cuts[k].t < t) ++k;
                                if (k >= cuts.size() || t - cuts[k - 1].t < 1e-6 || cuts[k].t - t < 1e-6) continue;
                                const Across a = cuts[k - 1], c = cuts[k];
                                cuts.insert(cuts.begin() + static_cast<std::ptrdiff_t>(k),
                                            {t, a.rapids + (c.rapids - a.rapids) * static_cast<float>((t - a.t) / (c.t - a.t))});
                            }
                        }
                    }
                    const auto slope_at = [&](double t) {
                        if (sheer || !(run > 1e-6)) return own;
                        const double in = t * run, left = run - in;
                        if (in < turns_in && in <= left) return banks[p].slope + (own - banks[p].slope) * (in / turns_in);
                        if (left < turns_in) return banks[p + 1].slope + (own - banks[p + 1].slope) * (left / turns_in);
                        return own;
                    };
                    // The river's own place at each corner (render::WaterVertex::course_along: its foam
                    // lines and standing waves are laid out down its course): metres down it, wrapped to
                    // the period. Where it wraps inside the stretch, a cut with corners either side of it
                    // (the last of one turn, the first of the next), so no triangle spans the wrap.
                    const double period = static_cast<double>(render::k_water_course_period);
                    // (A stretch that starts a hair short of a wrap starts past it: the wrap, too near its
                    // start for a cut of its own, was skipped with the turn left behind, every corner after
                    // it a period too far.)
                    const double turn = std::floor((course[p] + 1e-6 * run) / period);
                    if (run > 1e-6) {
                        for (double at_wrap = (turn + 1.0) * period; at_wrap < course[p] + run; at_wrap += period) {
                            const double t = (at_wrap - course[p]) / run;
                            if (!(t > 1e-6 && t < 1.0 - 1e-6)) continue;
                            usize k = 1;
                            while (k < cuts.size() && cuts[k].t < t) ++k;
                            const Across& a = cuts[k - 1];
                            const Across& c = cuts[std::min(k, cuts.size() - 1)];
                            if (std::fabs(t - a.t) <= 1e-6) {
                                cuts[k - 1].wrap = true;
                            } else if (std::fabs(c.t - t) <= 1e-6) {
                                cuts[std::min(k, cuts.size() - 1)].wrap = true;
                            } else {
                                const double f = c.t > a.t ? (t - a.t) / (c.t - a.t) : 0.0;
                                cuts.insert(cuts.begin() + static_cast<std::ptrdiff_t>(k),
                                            {t, a.rapids + (c.rapids - a.rapids) * static_cast<float>(f), true});
                            }
                        }
                    }
                    // Two corners across at each cut, shared by the quads either side of it (a wrap's:
                    // two either side).
                    const auto thins_here = [&](usize end) { return !sheer && thins_in(p, end); };
                    const bool bows = !sheer && (bow[p] > 0.0 || bow[p + 1] > 0.0);
                    const u32 columns = thins_here(0) || thins_here(1) ? mouth_columns : bows ? bow_columns : 1u;
                    std::vector<std::pair<u32, u32>> corners; // (each cut's, for the quad before it and the one after)
                    corners.reserve(cuts.size());
                    double turns = turn;
                    for (const Across& cut : cuts) {
                        const Bank bank = lerp_bank(banks[p], banks[p + 1], cut.t);
                        const float level =
                            w.path[p].level + (w.path[p + 1].level - w.path[p].level) * static_cast<float>(cut.t);
                        const double width = std::hypot(bank.rx - bank.lx, bank.rz - bank.lz), slope = slope_at(cut.t);
                        const float thin = sheer ? 0.0f : static_cast<float>(thinned_at(course[p] + run * cut.t));
                        // (Straight where its course wraps: the two rows there are one.)
                        const double here = course[p] + run * cut.t;
                        const double from_wrap = std::fabs(here - period * std::round(here / period));
                        const double most = bows ? (bow[p] + (bow[p + 1] - bow[p]) * cut.t) * std::min(from_wrap / k_bow_wrap, 1.0) : 0.0;
                        const auto put = [&](double along) {
                            const u32 at = static_cast<u32>(b.vertices.size());
                            for (u32 j = 0; j <= columns; ++j) {
                                const double f = static_cast<double>(j) / static_cast<double>(columns);
                                const double off = 2.0 * f - 1.0;
                                const double on = most > 0.0 ? most * (1.0 - off * off * off * off) *
                                                                   (0.25 + 0.75 * wander(here / 14.0, f * width / 3.5))
                                                             : 0.0;
                                const double tl = std::max(std::hypot(bank.tx, bank.tz), 1e-9);
                                render::WaterVertex v = vertex(bank.lx + (bank.rx - bank.lx) * f + bank.tx / tl * on, level,
                                                               bank.lz + (bank.rz - bank.lz) * f + bank.tz / tl * on, bank.fx, bank.fz);
                                v.rapids = cut.rapids;
                                v.slope_x = static_cast<float>(bank.tx * slope);
                                v.slope_z = static_cast<float>(bank.tz * slope);
                                v.course_along = static_cast<float>(std::clamp(along + on, 0.0, period));
                                v.course_across = static_cast<float>(std::min(width, static_cast<double>(render::k_water_course_across_most)) * f);
                                v.course_width = static_cast<float>(width);
                                v.thinned = thin;
                                b.vertices.push_back(v);
                            }
                            return at;
                        };
                        const double along = course[p] + run * cut.t - turns * period;
                        if (cut.wrap) {
                            const u32 before = put(period);
                            turns += 1.0;
                            corners.push_back({before, put(0.0)});
                        } else {
                            const u32 at = put(along);
                            corners.push_back({at, at});
                        }
                    }
                    const auto strip = [&](std::vector<u32>& to, u32 at, u32 next) {
                        for (u32 j = 0; j < columns; ++j)
                            to.insert(to.end(), {at + j, next + j, at + j + 1, at + j + 1, next + j, next + j + 1});
                    };
                    // Under it, where it thins out toward a mouth: the same surface as the still water it runs into
                    // (its look, its swell), whole, cut across as the plume is that goes on from it.
                    for (const usize end : {usize{0}, usize{1}}) {
                        if (!thins_here(end)) continue;
                        const double mouth = course[mouth_at[end]];
                        const double lo = end == 0 ? mouth : mouth - thins[end], hi = end == 0 ? mouth + thins[end] : mouth;
                        const bool sea = ends[end].body->kind == world::WaterKind::sea;
                        for (usize k = 0; k + 1 < cuts.size(); ++k) {
                            const double middle = course[p] + run * 0.5 * (cuts[k].t + cuts[k + 1].t);
                            if (!(middle > lo && middle < hi)) continue;
                            const u32 first = static_cast<u32>(b.vertices.size());
                            for (const u32 at : {corners[k].second, corners[k + 1].first}) {
                                for (u32 j = 0; j <= columns; ++j) {
                                    render::WaterVertex v = b.vertices[at + j];
                                    v.look = end == 0 ? 1u : 2u; // (the still water's, put on when put together)
                                    v.swell = sea;
                                    // (Level where the still water begins, as that is.)
                                    v.slope_x *= 1.0f - v.thinned;
                                    v.slope_z *= 1.0f - v.thinned;
                                    // (Its sides on a sea as the plume's begin, river_plume.)
                                    const double in = 1.0 - std::fabs(1.0 - 2.0 * static_cast<double>(j) / static_cast<double>(columns));
                                    v.thinned = sea ? static_cast<float>((1.0 - smooth01(2.0 * in)) *
                                                                         near_still(v.position.y - static_cast<double>(ends[end].body->level)))
                                                    : 0.0f;
                                    b.vertices.push_back(v);
                                }
                            }
                            strip(first_drawn, first, first + columns + 1);
                        }
                    }
                    for (usize k = 0; k + 1 < cuts.size(); ++k) strip(b.indices, corners[k].second, corners[k + 1].first);
                }
                b.indices.insert(b.indices.begin() + static_cast<std::ptrdiff_t>(river_from), first_drawn.begin(), first_drawn.end());
                // Each fall's sheet (fall_sheets), after the river's stretches (drawn over the pool it
                // lands on: the water pass blends it over them). Two corners across each row, on the
                // river's own banks there: it stays in the river's channel however that bends.
                for (const FallSheet& f : falls) {
                    const u32 first = static_cast<u32>(b.vertices.size());
                    const usize rows = f.rows.size();
                    for (usize k = 0; k < rows; ++k) {
                        const FallRow& r = f.rows[k];
                        // (Its top the river's own banks at its lip, to meet the stretch above; past
                        // the river's end, its last banks carried straight on.)
                        const Bank bank = k == 0 ? banks[f.top]
                                                 : lerp_bank(banks[r.stretch], banks[std::min(r.stretch + 1, n - 1)], r.part);
                        const double lx = bank.lx + r.tx * r.past, lz = bank.lz + r.tz * r.past;
                        const double rx = bank.rx + r.tx * r.past, rz = bank.rz + r.tz * r.past;
                        // How it slopes there: over the rows either side (sheer: the steepest kept).
                        // (Over k_fall_slope_span of the sheet each way, not the next row alone: down a
                        // recipe's metre-long steps the rows' own slopes go steep, flat, steep, and the
                        // sheet was lit and broken up in bands across it, PC water_sandbox5.)
                        usize above = k, below = k;
                        const auto apart = [&](usize q) { return std::hypot(f.rows[q].along - r.along, f.rows[q].y - r.y); };
                        while (above > 0 && apart(above) < k_fall_slope_span) --above;
                        while (below + 1 < rows && apart(below) < k_fall_slope_span) ++below;
                        const FallRow& up = f.rows[above];
                        const FallRow& down = f.rows[below];
                        const double run = down.along - up.along, drop = up.y - down.y;
                        const double slope =
                            run > 1e-6 ? std::clamp(drop / run, 0.0, k_slope_most) : (drop > 0.0 ? k_slope_most : 0.0);
                        const double width = std::hypot(rx - lx, rz - lz);
                        for (const bool left : {true, false}) {
                            render::WaterVertex v = vertex(left ? lx : rx, r.y, left ? lz : rz,
                                                           static_cast<float>(r.tx) * w.flow, static_cast<float>(r.tz) * w.flow);
                            v.rapids = 1.0f;
                            v.slope_x = static_cast<float>(-r.tx * slope);
                            v.slope_z = static_cast<float>(-r.tz * slope);
                            v.fall_time = static_cast<float>(r.time);
                            v.fall_across = left ? 0.0f : static_cast<float>(width);
                            v.fall_width = static_cast<float>(width);
                            b.vertices.push_back(v);
                        }
                    }
                    for (usize k = 0; k + 1 < rows; ++k) {
                        const u32 at = first + static_cast<u32>(2 * k);
                        b.indices.insert(b.indices.end(), {at, at + 2, at + 1, at + 1, at + 2, at + 3});
                    }
                }
            }
            bodies.push_back(std::move(b));
        }
        m_bodies = std::move(bodies);
        assemble();
    }
}

void WaterMeshes::set_cut(std::optional<Cut> cut) {
    if (cut == m_cut) return;
    m_cut = cut;
    if (m_built) assemble();
}

namespace {

render::WaterVertex mix(const render::WaterVertex& a, const render::WaterVertex& b, double t) {
    const float f = static_cast<float>(t);
    render::WaterVertex v = a;
    v.position = a.position + (b.position - a.position) * t;
    v.flow_x = a.flow_x + (b.flow_x - a.flow_x) * f;
    v.flow_z = a.flow_z + (b.flow_z - a.flow_z) * f;
    v.rapids = a.rapids + (b.rapids - a.rapids) * f;
    v.slope_x = a.slope_x + (b.slope_x - a.slope_x) * f;
    v.slope_z = a.slope_z + (b.slope_z - a.slope_z) * f;
    v.thinned = a.thinned + (b.thinned - a.thinned) * f;
    if (a.course_along >= 0.0f && b.course_along >= 0.0f) {
        v.course_along = a.course_along + (b.course_along - a.course_along) * f;
        v.course_across = a.course_across + (b.course_across - a.course_across) * f;
        v.course_width = a.course_width + (b.course_width - a.course_width) * f;
    } else {
        v.course_along = -1.0f;
        v.course_across = 0.0f;
    }
    if (a.fall_time >= 0.0f && b.fall_time >= 0.0f) {
        v.fall_time = a.fall_time + (b.fall_time - a.fall_time) * f;
        v.fall_across = a.fall_across + (b.fall_across - a.fall_across) * f;
        v.fall_width = a.fall_width + (b.fall_width - a.fall_width) * f;
    }
    return v;
}

// The part of a convex polygon where sign * (x or z) >= sign * at.
std::vector<render::WaterVertex> clip(const std::vector<render::WaterVertex>& in, bool along_x, double at, double sign) {
    std::vector<render::WaterVertex> out;
    const auto side = [&](const render::WaterVertex& v) {
        return sign * ((along_x ? v.position.x : v.position.z) - at);
    };
    for (usize i = 0; i < in.size(); ++i) {
        const render::WaterVertex& a = in[i];
        const render::WaterVertex& b = in[(i + 1) % in.size()];
        const double sa = side(a), sb = side(b);
        if (sa >= 0.0) out.push_back(a);
        if ((sa >= 0.0) != (sb >= 0.0)) out.push_back(mix(a, b, sa / (sa - sb)));
    }
    return out;
}

// A triangle less a rectangle: up to four convex pieces (west of it, east
// of it, then between those south and north of it), each as a fan.
void cut_triangle(const std::array<render::WaterVertex, 3>& t, const WaterMeshes::Cut& c,
                  std::vector<render::WaterVertex>& vertices, std::vector<u32>& indices) {
    const auto emit = [&](const std::vector<render::WaterVertex>& piece) {
        if (piece.size() < 3) return;
        const u32 base = static_cast<u32>(vertices.size());
        vertices.insert(vertices.end(), piece.begin(), piece.end());
        for (u32 k = 1; k + 1 < piece.size(); ++k) {
            indices.insert(indices.end(), {base, base + k, base + k + 1});
        }
    };
    std::vector<render::WaterVertex> p(t.begin(), t.end());
    emit(clip(p, true, c.x0, -1.0));
    p = clip(p, true, c.x0, 1.0);
    emit(clip(p, true, c.x1, 1.0));
    p = clip(p, true, c.x1, -1.0);
    emit(clip(p, false, c.z0, -1.0));
    p = clip(p, false, c.z0, 1.0);
    emit(clip(p, false, c.z1, 1.0));
}

} // namespace

void WaterMeshes::assemble() {
    ++m_version;
    m_vertices.clear();
    m_indices.clear();
    m_looks.clear();
    m_seas.clear();
    m_reflectors.clear();
    m_under_seas = 0;
    m_broken = 0;
    // Looks in the scene's order; bodies lowest first.
    std::vector<u32> look(m_bodies.size(), 0);
    std::vector<usize> order;
    for (usize i = 0; i < m_bodies.size(); ++i) {
        const world::Water& w = m_bodies[i].water;
        if (!w.visible || m_looks.size() >= render::k_max_water_looks) continue;
        if (m_bodies[i].broken) ++m_broken;
        look[i] = static_cast<u32>(m_looks.size());
        m_looks.push_back(water_look(w));
        for (const Body& sea : m_bodies) { // (a river that runs out into a sea with a tide goes with it)
            if (!world::tidal_river(w, sea.water, m_seen)) continue;
            m_looks.back().tidal = true;
            m_looks.back().level = static_cast<double>(sea.water.level);
        }
        order.push_back(i);
    }
    std::stable_sort(order.begin(), order.end(),
                     [&](usize a, usize b) { return order_level(m_bodies[a].water) < order_level(m_bodies[b].water); });
    for (const usize i : order) {
        const Body& b = m_bodies[i];
        const u32 base = static_cast<u32>(m_vertices.size());
        if (b.water.kind == world::WaterKind::sea) {
            if (m_seas.empty()) m_under_seas = static_cast<u32>(m_indices.size());
            m_seas.push_back({static_cast<double>(b.water.level), look[i]}); // (the renderer draws its rings)
            continue;
        }
        const bool lake = b.water.kind == world::WaterKind::lake;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        if (lake && !b.broken && !b.indices.empty() && world::water_bounds(b.water, x0, z0, x1, z1)) {
            render::Reflector r;
            r.center = {0.5 * (x0 + x1), static_cast<double>(b.water.level), 0.5 * (z0 + z1)};
            r.across = {static_cast<float>(0.5 * (x1 - x0)), 0.0f, 0.0f};
            r.up = {0.0f, 0.0f, -static_cast<float>(0.5 * (z1 - z0))}; // (facing up)
            r.water = true;
            m_reflectors.push_back(r);
        }
        // (A plume's corners: the look of the still water they lie on, where it is drawn; riding the swell
        // only on a sea that is.)
        u32 still_look[2] = {look[i], look[i]};
        bool still_sea[2] = {false, false};
        for (const usize e : {usize{0}, usize{1}}) {
            if (b.still_name[e].empty()) continue;
            for (const usize j : order) {
                if (m_bodies[j].water.name != b.still_name[e] || m_bodies[j].water.kind == world::WaterKind::river) continue;
                still_look[e] = look[j];
                still_sea[e] = m_bodies[j].water.kind == world::WaterKind::sea;
                break;
            }
        }
        for (render::WaterVertex v : b.vertices) {
            if (v.look == 1 || v.look == 2) {
                const usize e = v.look - 1;
                v.swell = v.swell && still_sea[e];
                v.look = still_look[e];
            } else {
                v.swell = false;
                v.look = look[i];
            }
            if (lake) v.position.y = b.water.level;
            m_vertices.push_back(v);
        }
        if (!m_cut) {
            for (const u32 t : b.indices) m_indices.push_back(base + t);
            continue;
        }
        // Left out where the water that moves is drawn: triangles inside the
        // cut dropped, those crossing it cut (their pieces' corners new).
        const Cut& c = *m_cut;
        for (usize k = 0; k + 2 < b.indices.size(); k += 3) {
            const std::array<render::WaterVertex, 3> t{m_vertices[base + b.indices[k]], m_vertices[base + b.indices[k + 1]],
                                                       m_vertices[base + b.indices[k + 2]]};
            double lo_x = t[0].position.x, hi_x = lo_x, lo_z = t[0].position.z, hi_z = lo_z;
            for (const render::WaterVertex& v : t) {
                lo_x = std::min(lo_x, v.position.x);
                hi_x = std::max(hi_x, v.position.x);
                lo_z = std::min(lo_z, v.position.z);
                hi_z = std::max(hi_z, v.position.z);
            }
            if (hi_x <= c.x0 || lo_x >= c.x1 || hi_z <= c.z0 || lo_z >= c.z1) {
                m_indices.insert(m_indices.end(), {base + b.indices[k], base + b.indices[k + 1], base + b.indices[k + 2]});
            } else if (!(lo_x >= c.x0 && hi_x <= c.x1 && lo_z >= c.z0 && hi_z <= c.z1)) {
                cut_triangle(t, c, m_vertices, m_indices);
            }
        }
    }
}

} // namespace giant::editor
