#include "grid_snap.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace giant::editor {

namespace {

double& at(DVec3& v, usize axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }
double at(const DVec3& v, usize axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

// An origin this close to a face of its box lies on it (a piece made with its origin on a corner or an edge).
constexpr double k_on_face = 0.01; // metres

constexpr const char* k_anchor_names[] = {"automatic", "pivot", "corner"};

} // namespace

const char* to_string(GridAnchor anchor) { return k_anchor_names[static_cast<usize>(anchor)]; }

std::optional<GridAnchor> grid_anchor_from_string(const char* name) {
    for (usize i = 0; i < std::size(k_anchor_names); ++i) {
        if (std::strcmp(name, k_anchor_names[i]) == 0) return static_cast<GridAnchor>(i);
    }
    return std::nullopt;
}

double to_step(double v, double step) {
    if (!(step > 0.0) || !std::isfinite(v)) return v;
    return std::round(v / step) * step;
}

double grid_step(float step) { return std::round(static_cast<double>(step) * 1e6) / 1e6; }

std::array<bool, 3> moved_axes(const DVec3& from, const DVec3& to, double tolerance) {
    return {std::abs(to.x - from.x) > tolerance, std::abs(to.y - from.y) > tolerance, std::abs(to.z - from.z) > tolerance};
}

DVec3 grid_offset(const DVec3& pivot, const std::optional<WorldBox>& box, double step, GridAnchor anchor, std::array<bool, 3> axes) {
    DVec3 offset{};
    if (!(step > 0.0)) return offset;
    for (usize a = 0; a < 3; ++a) {
        if (!axes[a]) continue;
        double from = at(pivot, a);
        if (box && anchor != GridAnchor::pivot) {
            const double lo = at(box->lo, a);
            const double hi = at(box->hi, a);
            const bool on_face = std::abs(from - lo) <= k_on_face || std::abs(from - hi) <= k_on_face;
            if (anchor == GridAnchor::corner || !on_face) from = lo;
        }
        at(offset, a) = to_step(from, step) - from;
    }
    return offset;
}

PieceSnap snap_to_pieces(const WorldBox& moving, std::span<const WorldBox> others, double reach, std::array<bool, 3> axes) {
    PieceSnap out;
    if (!(reach > 0.0)) return out;
    std::array<double, 3> best{reach, reach, reach};
    for (const WorldBox& o : others) {
        // Near on every axis: apart by no more than the reach (or overlapping).
        bool near = true;
        for (usize a = 0; a < 3 && near; ++a) {
            const double gap = std::max(at(o.lo, a) - at(moving.hi, a), at(moving.lo, a) - at(o.hi, a));
            near = gap <= reach;
        }
        if (!near) continue;
        for (usize a = 0; a < 3; ++a) {
            if (!axes[a]) continue;
            const double faces[2] = {at(o.lo, a), at(o.hi, a)};
            const double mine[2] = {at(moving.lo, a), at(moving.hi, a)};
            for (const double f : faces) {
                for (const double m : mine) {
                    const double d = f - m;
                    if (std::abs(d) < best[a] || (!out.snapped[a] && std::abs(d) <= best[a])) {
                        best[a] = std::abs(d);
                        at(out.offset, a) = d;
                        out.snapped[a] = true;
                    }
                }
            }
        }
    }
    return out;
}

std::array<i64, 3> SnapNeighbours::cell_of(const DVec3& p) const {
    return {static_cast<i64>(std::floor(p.x / m_cell)), static_cast<i64>(std::floor(p.y / m_cell)),
            static_cast<i64>(std::floor(p.z / m_cell))};
}

u64 SnapNeighbours::key(i64 x, i64 y, i64 z) {
    // (Cells that share a key only add boxes to try: every one is still tested.)
    return static_cast<u64>(x) * 73856093ull ^ static_cast<u64>(y) * 19349663ull ^ static_cast<u64>(z) * 83492791ull;
}

namespace {
constexpr i64 k_most_cells = 512; // a box over more cells than this is tried by every query instead
}

void SnapNeighbours::add(const WorldBox& b) {
    const u32 index = static_cast<u32>(m_boxes.size());
    m_boxes.push_back(b);
    m_seen.push_back(0);
    const std::array<i64, 3> lo = cell_of(b.lo);
    const std::array<i64, 3> hi = cell_of(b.hi);
    const i64 count = (hi[0] - lo[0] + 1) * (hi[1] - lo[1] + 1) * (hi[2] - lo[2] + 1);
    if (count > k_most_cells || count <= 0) {
        m_big.push_back(index);
        return;
    }
    for (i64 x = lo[0]; x <= hi[0]; ++x)
        for (i64 y = lo[1]; y <= hi[1]; ++y)
            for (i64 z = lo[2]; z <= hi[2]; ++z) m_cells[key(x, y, z)].push_back(index);
}

void SnapNeighbours::near(const WorldBox& b, double reach, std::vector<WorldBox>& out) const {
    out.clear();
    if (++m_query == 0) { // (wrapped: start the marks again)
        std::fill(m_seen.begin(), m_seen.end(), 0u);
        m_query = 1;
    }
    const DVec3 r{reach, reach, reach};
    const WorldBox wide{b.lo - r, b.hi + r};
    const auto take = [&](u32 i) {
        if (m_seen[i] == m_query) return;
        m_seen[i] = m_query;
        const WorldBox& o = m_boxes[i];
        if (o.lo.x <= wide.hi.x && o.hi.x >= wide.lo.x && o.lo.y <= wide.hi.y && o.hi.y >= wide.lo.y && o.lo.z <= wide.hi.z &&
            o.hi.z >= wide.lo.z) {
            out.push_back(o);
        }
    };
    for (const u32 i : m_big) take(i);
    const std::array<i64, 3> lo = cell_of(wide.lo);
    const std::array<i64, 3> hi = cell_of(wide.hi);
    const i64 count = (hi[0] - lo[0] + 1) * (hi[1] - lo[1] + 1) * (hi[2] - lo[2] + 1);
    if (count > k_most_cells || count <= 0) { // (a huge piece moved: every box)
        for (u32 i = 0; i < m_boxes.size(); ++i) take(i);
        return;
    }
    for (i64 x = lo[0]; x <= hi[0]; ++x)
        for (i64 y = lo[1]; y <= hi[1]; ++y)
            for (i64 z = lo[2]; z <= hi[2]; ++z) {
                if (const auto found = m_cells.find(key(x, y, z)); found != m_cells.end()) {
                    for (const u32 i : found->second) take(i);
                }
            }
}

bool SnapNeighbours::covers(const WorldBox& b) const {
    const double slack = radius * 0.5;
    return radius > 0.0 && b.lo.x >= around.lo.x - slack && b.lo.y >= around.lo.y - slack && b.lo.z >= around.lo.z - slack &&
           b.hi.x <= around.hi.x + slack && b.hi.y <= around.hi.y + slack && b.hi.z <= around.hi.z + slack;
}

WorldBox world_box(const DVec3& position, const Quat& rotation, const Vec3& scale, const Vec3& lo, const Vec3& hi) {
    const Vec3 s_lo{lo.x * scale.x, lo.y * scale.y, lo.z * scale.z};
    const Vec3 s_hi{hi.x * scale.x, hi.y * scale.y, hi.z * scale.z};
    const Vec3 mid = rotate(rotation, (s_lo + s_hi) * 0.5f);
    const Vec3 half = (s_hi - s_lo) * 0.5f;
    // The turned box's reach along each world axis: |R| times the half sizes.
    const Vec3 ax = rotate(rotation, Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 ay = rotate(rotation, Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 az = rotate(rotation, Vec3{0.0f, 0.0f, 1.0f});
    const auto reach = [&](float x, float y, float z) {
        return static_cast<double>(std::abs(x * half.x) + std::abs(y * half.y) + std::abs(z * half.z));
    };
    // (Float rounding of a quarter turn leaves ~1e-7 m of the other axis: rounded off to a micrometre.)
    const auto clean = [](double v) { return std::round(v * 1e6) / 1e6; };
    const DVec3 r{clean(reach(ax.x, ay.x, az.x)), clean(reach(ax.y, ay.y, az.y)), clean(reach(ax.z, ay.z, az.z))};
    const DVec3 c{position.x + clean(static_cast<double>(mid.x)), position.y + clean(static_cast<double>(mid.y)),
                  position.z + clean(static_cast<double>(mid.z))};
    return {c - r, c + r};
}

} // namespace giant::editor
