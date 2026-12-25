#include "footprint.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

namespace giant::editor {

namespace {

bool finite3(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

Vec3 apply(const Mat4& m, const Vec3& p) {
    return {m.at(0, 0) * p.x + m.at(0, 1) * p.y + m.at(0, 2) * p.z + m.at(0, 3),
            m.at(1, 0) * p.x + m.at(1, 1) * p.y + m.at(1, 2) * p.z + m.at(1, 3),
            m.at(2, 0) * p.x + m.at(2, 1) * p.y + m.at(2, 2) * p.z + m.at(2, 3)};
}

Vec3 turn(const Mat4& m, const Vec3& d) {
    return {m.at(0, 0) * d.x + m.at(0, 1) * d.y + m.at(0, 2) * d.z, m.at(1, 0) * d.x + m.at(1, 1) * d.y + m.at(1, 2) * d.z,
            m.at(2, 0) * d.x + m.at(2, 1) * d.y + m.at(2, 2) * d.z};
}

// A box blur `r` cells each way over a grid (`w` by `h`), along rows then columns.
void blur(std::vector<float>& g, u32 w, u32 h, i32 r) {
    if (r <= 0) return;
    std::vector<float> t(g.size());
    const float n = static_cast<float>(2 * r + 1);
    for (u32 y = 0; y < h; ++y) {
        for (u32 x = 0; x < w; ++x) {
            float s = 0.0f;
            for (i32 k = -r; k <= r; ++k) {
                const i64 xx = static_cast<i64>(x) + k;
                if (xx >= 0 && xx < static_cast<i64>(w)) s += g[usize{y} * w + static_cast<usize>(xx)];
            }
            t[usize{y} * w + x] = s / n;
        }
    }
    for (u32 y = 0; y < h; ++y) {
        for (u32 x = 0; x < w; ++x) {
            float s = 0.0f;
            for (i32 k = -r; k <= r; ++k) {
                const i64 yy = static_cast<i64>(y) + k;
                if (yy >= 0 && yy < static_cast<i64>(h)) s += t[static_cast<usize>(yy) * w + x];
            }
            g[usize{y} * w + x] = s / n;
        }
    }
}

} // namespace

std::optional<PosedSole> pose_sole(const anim::FootSole& sole, std::span<const Mat4> model, const world::Transform& at) {
    if (sole.points.empty() || sole.joint >= model.size() || !(sole.cell > 0.0f)) return std::nullopt;
    PosedSole out;
    out.origin = at.position;
    out.points.reserve(sole.points.size());
    const auto place = [&](const Vec3& m) { return rotate(at.rotation, Vec3{m.x * at.scale.x, m.y * at.scale.y, m.z * at.scale.z}); };
    for (const anim::FootSole::Point& p : sole.points) {
        if (p.joint >= model.size()) return std::nullopt;
        const Vec3 w = place(apply(model[p.joint], p.at));
        if (!finite3(w)) return std::nullopt;
        out.points.push_back(w);
    }
    out.forward = place(turn(model[sole.joint], sole.forward));
    // Its cell at the size it is drawn (the joints' own scale, then the entity's: the largest way).
    const Vec3 c = turn(model[sole.joint], Vec3{sole.cell, 0.0f, 0.0f});
    const float scale = std::max({std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)});
    out.cell = length(c) * scale;
    if (!finite3(out.forward) || !(out.cell > 0.0f) || !std::isfinite(out.cell)) return std::nullopt;
    return out;
}

DVec3 sole_middle(const PosedSole& sole) {
    if (sole.points.empty()) return sole.origin;
    float lo_x = sole.points[0].x, hi_x = lo_x, lo_z = sole.points[0].z, hi_z = lo_z, low = sole.points[0].y;
    for (const Vec3& p : sole.points) {
        lo_x = std::min(lo_x, p.x);
        hi_x = std::max(hi_x, p.x);
        lo_z = std::min(lo_z, p.z);
        hi_z = std::max(hi_z, p.z);
        low = std::min(low, p.y);
    }
    return sole.origin + DVec3{0.5 * (static_cast<double>(lo_x) + hi_x), static_cast<double>(low), 0.5 * (static_cast<double>(lo_z) + hi_z)};
}

std::optional<world::Dent> press_sole(const PosedSole& sole, float depth, const world::GroundGive& ground) {
    const float give = std::isfinite(ground.give) ? std::max(ground.give, 0.0f) : 1.0f;
    const float sink = depth * give;
    if (sole.points.size() < 4 || !(sink > 0.0f) || !std::isfinite(sink) || !(sole.cell > 0.0f)) return std::nullopt;
    // Its frame: u along the way its toes point (level), v across.
    double fx = sole.forward.x, fz = sole.forward.z;
    const double fl = std::hypot(fx, fz);
    if (!(fl > 1e-9)) return std::nullopt;
    fx /= fl;
    fz /= fl;
    const DVec3 middle = sole_middle(sole);
    const double mx = middle.x - sole.origin.x, mz = middle.z - sole.origin.z;
    struct Flat {
        double u, v;
        float h;
    };
    std::vector<Flat> flat;
    flat.reserve(sole.points.size());
    double lo_u = std::numeric_limits<double>::max(), hi_u = -lo_u, lo_v = lo_u, hi_v = -lo_u;
    float low = std::numeric_limits<float>::max();
    for (const Vec3& p : sole.points) {
        const double dx = p.x - mx, dz = p.z - mz;
        const Flat f{dx * fx + dz * fz, dz * fx - dx * fz, p.y};
        lo_u = std::min(lo_u, f.u);
        hi_u = std::max(hi_u, f.u);
        lo_v = std::min(lo_v, f.v);
        hi_v = std::max(hi_v, f.v);
        low = std::min(low, f.h);
        flat.push_back(f);
    }
    const double length_m = hi_u - lo_u, width = hi_v - lo_v;
    if (!(length_m > 0.0) || !(width > 0.0)) return std::nullopt;
    const float soften = std::isfinite(ground.soften) ? std::clamp(ground.soften, 0.0f, 1.0f) : 0.0f;
    const float rim = std::isfinite(ground.rim) ? std::clamp(ground.rim, 0.0f, 1.0f) : 0.0f;
    // Round it: the rim's band (a fifth of its width) and its slump, past the outline.
    const double rim_band = rim > 0.0f ? 0.2 * width : 0.0;
    const double slump = static_cast<double>(soften) * width / 3.0;
    const double margin = std::max(rim_band, slump) + 1.0 * static_cast<double>(sole.cell);
    double cell = static_cast<double>(sole.cell);
    const double span = std::max(length_m, width) + 2.0 * margin;
    cell = std::max(cell, span / static_cast<double>(k_max_print_side - 1));
    const u32 along = std::clamp<u32>(static_cast<u32>(std::ceil((length_m + 2.0 * margin) / cell)) + 1, 2, k_max_print_side);
    const u32 across = std::clamp<u32>(static_cast<u32>(std::ceil((width + 2.0 * margin) / cell)) + 1, 2, k_max_print_side);
    const double u0 = lo_u - margin, v0 = lo_v - margin;
    // The lowest point in each cell (the nearest cell to each), then cells with none filled from
    // their neighbours where the sole is round them (a coarse mesh, or one made coarser here).
    const float none = std::numeric_limits<float>::max();
    std::vector<float> lowest(usize{along} * across, none);
    for (const Flat& f : flat) {
        const i64 i = static_cast<i64>(std::lround((f.u - u0) / cell)), j = static_cast<i64>(std::lround((f.v - v0) / cell));
        if (i < 0 || j < 0 || i >= static_cast<i64>(along) || j >= static_cast<i64>(across)) continue;
        float& at = lowest[static_cast<usize>(j) * along + static_cast<usize>(i)];
        at = std::min(at, f.h);
    }
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<float> next = lowest;
        for (u32 j = 0; j < across; ++j) {
            for (u32 i = 0; i < along; ++i) {
                if (lowest[usize{j} * along + i] != none) continue;
                int count = 0;
                float least = none;
                for (i32 dj = -1; dj <= 1; ++dj) {
                    for (i32 di = -1; di <= 1; ++di) {
                        const i64 x = static_cast<i64>(i) + di, y = static_cast<i64>(j) + dj;
                        if ((di == 0 && dj == 0) || x < 0 || y < 0 || x >= static_cast<i64>(along) || y >= static_cast<i64>(across)) continue;
                        const float h = lowest[static_cast<usize>(y) * along + static_cast<usize>(x)];
                        if (h == none) continue;
                        ++count;
                        least = std::min(least, h);
                    }
                }
                // (Five of eight: a cell inside, not one beside the outline.)
                if (count >= 5) next[usize{j} * along + i] = least;
            }
        }
        lowest.swap(next);
    }
    // How far each cell sinks: the lowest point `sink`, the rest as much less as they stand higher.
    std::vector<float> press(lowest.size(), 0.0f);
    bool any = false;
    for (usize k = 0; k < lowest.size(); ++k) {
        if (lowest[k] == none) continue;
        press[k] = std::max(0.0f, sink - (lowest[k] - low));
        any = any || press[k] > 0.0f;
    }
    if (!any) return std::nullopt;
    blur(press, along, across, static_cast<i32>(std::lround(slump / cell)));
    // The rim: the ground pushed up beside where it sank, fading over its band.
    std::vector<float> offsets(press.size(), 0.0f);
    std::vector<float> near(press.size(), 0.0f);
    if (rim > 0.0f) {
        for (usize k = 0; k < press.size(); ++k) near[k] = std::min(press[k] / sink, 1.0f);
        blur(near, along, across, std::max<i32>(1, static_cast<i32>(std::lround(0.5 * rim_band / cell))));
    }
    float deepest = 0.0f;
    for (usize k = 0; k < press.size(); ++k) {
        const float pressed = std::min(press[k] / sink, 1.0f);
        const float up = rim * sink * std::min(1.0f, 2.0f * near[k]) * (1.0f - pressed) * (1.0f - pressed);
        offsets[k] = up - press[k];
        deepest = std::max(deepest, press[k]);
    }
    auto stamp = std::make_shared<world::DentStamp>();
    stamp->along = along;
    stamp->across = across;
    stamp->cell = cell;
    stamp->u0 = u0;
    stamp->v0 = v0;
    stamp->offsets = std::move(offsets);
    world::Dent dent;
    dent.radius = 0.5 * width;
    dent.stretch = static_cast<float>(std::max(1.0, length_m / width));
    dent.depth = deepest;
    dent.rim = rim;
    dent.yaw = static_cast<float>(std::atan2(fz, fx)); // (a dent's yaw: its length's way from +x toward +z)
    dent.stamp = std::move(stamp);
    return dent;
}

} // namespace giant::editor
