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

// A box blur `r` cells each way over a grid (`w` by `h`), along rows then columns, by running
// sums (as cheap for a wide one as a narrow one); past the edges counts as none.
void blur(std::vector<float>& g, u32 w, u32 h, i32 r) {
    if (r <= 0) return;
    const float n = static_cast<float>(2 * r + 1);
    const auto line = [&](usize first, usize step, u32 count, std::vector<float>& out) {
        // out[k]: the sum of the line's [k - r, k + r] / n.
        double sum = 0.0;
        for (i64 k = 0; k <= static_cast<i64>(r) && k < static_cast<i64>(count); ++k) sum += g[first + static_cast<usize>(k) * step];
        for (u32 k = 0; k < count; ++k) {
            out[k] = static_cast<float>(sum) / n;
            const i64 add = static_cast<i64>(k) + r + 1, drop = static_cast<i64>(k) - r;
            if (add < static_cast<i64>(count)) sum += g[first + static_cast<usize>(add) * step];
            if (drop >= 0) sum -= g[first + static_cast<usize>(drop) * step];
        }
    };
    std::vector<float> out(std::max(w, h));
    for (u32 y = 0; y < h; ++y) {
        line(usize{y} * w, 1, w, out);
        std::copy(out.begin(), out.begin() + w, g.begin() + static_cast<std::ptrdiff_t>(usize{y} * w));
    }
    for (u32 x = 0; x < w; ++x) {
        line(x, w, h, out);
        for (u32 y = 0; y < h; ++y) g[usize{y} * w + x] = out[y];
    }
}

// The sole's level frame: its points along (u) and across (v) the way its toes point, from
// `origin`'s level place; false when it points straight up or down.
bool level_frame(const Vec3& forward, double& fx, double& fz) {
    fx = forward.x;
    fz = forward.z;
    const double level = std::hypot(fx, fz);
    if (!(level > 1e-3 * static_cast<double>(length(forward))) || !(level > 0.0)) return false;
    fx /= level;
    fz /= level;
    return true;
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
    // Its cell at the size it is drawn: bind-space metres are the model's, times the entity's scale
    // (the largest way).
    const float scale = std::max({std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)});
    out.cell = sole.cell * scale;
    if (!finite3(out.forward) || !(out.cell > 0.0f) || !std::isfinite(out.cell)) return std::nullopt;
    return out;
}

double sole_length(const PosedSole& sole) {
    double fx = 1.0, fz = 0.0;
    if (sole.points.empty()) return 0.0;
    if (!level_frame(sole.forward, fx, fz)) {
        fx = 1.0;
        fz = 0.0;
    }
    double lo = std::numeric_limits<double>::max(), hi = -lo;
    for (const Vec3& p : sole.points) {
        const double u = p.x * fx + p.z * fz;
        lo = std::min(lo, u);
        hi = std::max(hi, u);
    }
    return hi - lo;
}

DVec3 sole_middle(const PosedSole& sole) {
    if (sole.points.empty()) return sole.origin;
    // The middle of its outline in its own frame (along and across the way its toes point), as the
    // print is laid out; else of its box on the ground.
    double fx = 1.0, fz = 0.0;
    if (!level_frame(sole.forward, fx, fz)) {
        fx = 1.0;
        fz = 0.0;
    }
    double lo_u = 1e300, hi_u = -1e300, lo_v = 1e300, hi_v = -1e300;
    float low = sole.points[0].y;
    for (const Vec3& p : sole.points) {
        const double u = p.x * fx + p.z * fz, v = p.z * fx - p.x * fz;
        lo_u = std::min(lo_u, u);
        hi_u = std::max(hi_u, u);
        lo_v = std::min(lo_v, v);
        hi_v = std::max(hi_v, v);
        low = std::min(low, p.y);
    }
    const double u = 0.5 * (lo_u + hi_u), v = 0.5 * (lo_v + hi_v);
    return sole.origin + DVec3{u * fx - v * fz, static_cast<double>(low), u * fz + v * fx};
}

std::optional<world::Dent> press_sole(const PosedSole& sole, float depth, const world::GroundGive& ground, double spacing) {
    const float give = std::isfinite(ground.give) ? std::max(ground.give, 0.0f) : 1.0f;
    const float sink = std::min(depth * give, k_max_print_depth);
    if (sole.points.size() < 4 || !(sink > 0.0f) || !std::isfinite(sink) || !(sole.cell > 0.0f) || !std::isfinite(sole.cell)) {
        return std::nullopt;
    }
    // Its frame: u along the way its toes point (level), v across.
    double fx = 1.0, fz = 0.0;
    if (!level_frame(sole.forward, fx, fz)) return std::nullopt;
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
    if (!(length_m > 0.0) || !(width > 0.0) || 0.5 * std::hypot(length_m, width) > k_max_print_reach) return std::nullopt;
    const float soften = std::isfinite(ground.soften) ? std::clamp(ground.soften, 0.0f, 1.0f) : 0.0f;
    const float rim = std::isfinite(ground.rim) ? std::clamp(ground.rim, 0.0f, 1.0f) : 0.0f;
    // Round it: the rim's band (a fifth of its width), its slump, and the ground's own spacing (the
    // print is smoothed over a sample, so every reader takes the shape the ground holds).
    const double rim_band = rim > 0.0f ? 0.2 * width : 0.0;
    const double slump = static_cast<double>(soften) * width / 3.0;
    const double smooth = std::isfinite(spacing) && spacing > 0.0 ? 0.5 * spacing : 0.0;
    double cell = static_cast<double>(sole.cell);
    const double reach_past = slump + smooth + rim_band; // (how far the blurs below spread it)
    cell = std::max(cell, (std::max(length_m, width) + 2.0 * reach_past) / static_cast<double>(k_max_print_side - 8));
    const i32 slump_cells = static_cast<i32>(std::lround(slump / cell));
    const i32 smooth_cells = static_cast<i32>(std::lround(smooth / cell));
    const i32 rim_cells = rim > 0.0f ? std::max<i32>(1, static_cast<i32>(std::lround(0.5 * rim_band / cell))) : 0;
    // A whole number of cells round it, so the points fall on the samples.
    const double margin = static_cast<double>(slump_cells + smooth_cells + 2 * rim_cells + 1) * cell;
    const u32 along = std::clamp<u32>(static_cast<u32>(std::ceil((length_m + 2.0 * margin) / cell - 1e-9)) + 1, 2, k_max_print_side);
    const u32 across = std::clamp<u32>(static_cast<u32>(std::ceil((width + 2.0 * margin) / cell - 1e-9)) + 1, 2, k_max_print_side);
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
    blur(press, along, across, slump_cells + smooth_cells);
    // The rim: the ground pushed up beside where it sank, fading over its band.
    std::vector<float> offsets(press.size(), 0.0f);
    std::vector<float> near(press.size(), 0.0f);
    if (rim > 0.0f) {
        for (usize k = 0; k < press.size(); ++k) near[k] = std::min(press[k] / sink, 1.0f);
        blur(near, along, across, rim_cells);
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
