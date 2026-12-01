#include "skin_lod.h"

#include <limits>
#include <algorithm>
#include <cmath>

namespace giant::render {

float pose_reach(std::span<const float> matrices, std::span<const float> joint_spheres) {
    constexpr float k_huge = 1e30f;
    const usize joints = std::min(matrices.size() / 12, joint_spheres.size() / 4);
    float reach = 0.0f;
    for (usize j = 0; j < joints; ++j) {
        const float* s = joint_spheres.data() + j * 4;
        if (!(s[3] >= 0.0f)) continue; // moves no vertex
        const float* m = matrices.data() + j * 12;
        float moved2 = 0.0f; // |(A - I) c + t|^2
        float norm2 = 0.0f;  // |A - I|_F^2
        for (usize r = 0; r < 3; ++r) {
            float row = m[r * 4 + 3];
            for (usize c = 0; c < 3; ++c) {
                const float a = m[r * 4 + c] - (r == c ? 1.0f : 0.0f);
                row += a * s[c];
                norm2 += a * a;
            }
            moved2 += row * row;
        }
        const float moved = std::sqrt(moved2) + std::sqrt(norm2) * s[3];
        if (!(moved < k_huge)) {
            return k_huge; // not finite (or absurd)
        }
        reach = std::max(reach, moved);
    }
    // A hair over, for rounding: the cut must never be finer than it shows.
    return reach * 1.0001f + 1e-6f;
}

float morph_reach(std::span<const float> matrices, std::span<const float> joint_spheres,
                  std::span<const float> weights, std::span<const float> morph_max) {
    constexpr float k_huge = 1e30f;
    float moved = 0.0f; // sum(|weight| * morph_max)
    for (usize t = 0; t < std::min(weights.size(), morph_max.size()); ++t) {
        moved += std::fabs(weights[t]) * morph_max[t];
    }
    if (moved == 0.0f) return 0.0f;
    float scale2 = 0.0f; // the largest |A|_1 |A|_inf (over |A|_2^2)
    const usize joints = std::min(matrices.size() / 12, joint_spheres.size() / 4);
    for (usize j = 0; j < joints; ++j) {
        if (!(joint_spheres[j * 4 + 3] >= 0.0f)) continue; // moves no vertex
        const float* m = matrices.data() + j * 12;
        float rows = 0.0f, columns = 0.0f;
        for (usize i = 0; i < 3; ++i) {
            rows = std::max(rows, std::fabs(m[i * 4]) + std::fabs(m[i * 4 + 1]) + std::fabs(m[i * 4 + 2]));
            columns = std::max(columns, std::fabs(m[i]) + std::fabs(m[4 + i]) + std::fabs(m[8 + i]));
        }
        scale2 = std::max(scale2, rows * columns);
    }
    const float reach = moved * std::sqrt(scale2);
    if (!(reach < k_huge)) return k_huge;
    return reach * 1.0001f + 1e-6f; // (a hair over, for rounding)
}

namespace {

// How much a 3x3 (9 numbers, row by row) stretches a length at most: the root of the
// largest eigenvalue of its transpose times itself (in closed form: it is symmetric), a
// hair over for rounding. 1 for a turn, the largest scale for a scale.
double most_stretch(const double* m) {
    double b[3][3] = {};
    for (usize i = 0; i < 3; ++i) {
        for (usize j = 0; j < 3; ++j) {
            for (usize r = 0; r < 3; ++r) b[i][j] += m[r * 3 + i] * m[r * 3 + j];
        }
    }
    const double off = b[0][1] * b[0][1] + b[0][2] * b[0][2] + b[1][2] * b[1][2];
    const double q = (b[0][0] + b[1][1] + b[2][2]) / 3.0;
    const double p2 = (b[0][0] - q) * (b[0][0] - q) + (b[1][1] - q) * (b[1][1] - q) + (b[2][2] - q) * (b[2][2] - q) + 2.0 * off;
    const double p = std::sqrt(p2 / 6.0);
    double most = std::max({b[0][0], b[1][1], b[2][2]});
    if (p > 0.0 && off > 0.0) {
        double c[3][3];
        for (usize i = 0; i < 3; ++i) {
            for (usize j = 0; j < 3; ++j) c[i][j] = (b[i][j] - (i == j ? q : 0.0)) / p;
        }
        const double det = c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) - c[0][1] * (c[1][0] * c[2][2] - c[1][2] * c[2][0]) +
                           c[0][2] * (c[1][0] * c[2][1] - c[1][1] * c[2][0]);
        const double phi = std::acos(std::clamp(det * 0.5, -1.0, 1.0)) / 3.0;
        most = q + 2.0 * p * std::cos(phi);
    }
    if (!std::isfinite(p2)) return std::numeric_limits<double>::quiet_NaN(); // (no number in: none out)
    return std::sqrt(std::max(most, 0.0)) * 1.0001;
}

} // namespace

SkinBall skin_ball(const float* m, const float* s, const DVec3& position, const Quat& rotation, const Vec3& scale,
                   float more) {
    SkinBall ball;
    if (!(s[3] >= 0.0f)) return ball;
    Vec3 c{};
    float* at[3] = {&c.x, &c.y, &c.z};
    for (usize r = 0; r < 3; ++r) {
        float row = m[r * 4 + 3];
        for (usize k = 0; k < 3; ++k) row += m[r * 4 + k] * s[k];
        *at[r] = row;
    }
    // The joint's 3x3, sized and turned as the instance is: what takes a bind offset to the world.
    double turn[9];
    for (usize k = 0; k < 3; ++k) {
        const Vec3 column = rotate(rotation, Vec3{m[k] * scale.x, m[4 + k] * scale.y, m[8 + k] * scale.z});
        turn[k] = static_cast<double>(column.x);
        turn[3 + k] = static_cast<double>(column.y);
        turn[6 + k] = static_cast<double>(column.z);
    }
    const Vec3 placed = rotate(rotation, Vec3{c.x * scale.x, c.y * scale.y, c.z * scale.z});
    const double stretch = most_stretch(turn);
    const double reach = static_cast<double>(s[3]) + static_cast<double>(std::max(more, 0.0f));
    const double radius = reach * stretch;
    const DVec3 centre = position + DVec3{static_cast<double>(placed.x), static_cast<double>(placed.y), static_cast<double>(placed.z)};
    if (!std::isfinite(radius) || !std::isfinite(centre.x) || !std::isfinite(centre.y) || !std::isfinite(centre.z)) return ball;
    ball.centre = centre;
    ball.radius = radius;
    ball.reach = reach;
    ball.stretch = stretch;
    std::copy(turn, turn + 9, ball.turn);
    return ball;
}

void skin_balls(std::span<const float> matrices, std::span<const float> joint_spheres, std::span<const float> more,
                const DVec3& position, const Quat& rotation, const Vec3& scale, std::vector<SkinBall>& out) {
    const usize joints = std::min(matrices.size() / 12, joint_spheres.size() / 4);
    out.assign(joints, SkinBall{});
    for (usize j = 0; j < joints; ++j) {
        out[j] = skin_ball(matrices.data() + j * 12, joint_spheres.data() + j * 4, position, rotation, scale,
                           j < more.size() ? more[j] : 0.0f);
    }
}

void joints_beside(std::span<const u16> joints, std::span<const u8> weights, std::span<const u32> indices, u32 joint_count,
                   std::vector<u32>& first, std::vector<u32>& beside) {
    first.clear();
    beside.clear();
    if (joint_count > k_max_beside_joints) return;
    const usize n = joint_count;
    std::vector<u64> met((n * n + 63) / 64, 0); // bit a * n + b: a and b share a triangle
    const usize vertices = std::min(joints.size(), weights.size()) / 4;
    u32 last[12] = {};
    usize last_count = 0;
    for (usize t = 0; t + 2 < indices.size(); t += 3) {
        u32 in[12];
        usize count = 0;
        for (usize c = 0; c < 3; ++c) {
            const usize v = indices[t + c];
            if (v >= vertices) continue;
            for (usize k = 0; k < 4; ++k) {
                const u32 j = joints[v * 4 + k];
                if (weights[v * 4 + k] == 0 || j >= joint_count) continue;
                if (std::find(in, in + count, j) == in + count) in[count++] = j;
            }
        }
        // (Most triangles hang on the joints the one before did.)
        if (count == last_count && std::equal(in, in + count, last)) continue;
        std::copy(in, in + count, last);
        last_count = count;
        for (usize a = 0; a < count; ++a) {
            for (usize b = 0; b < count; ++b) {
                if (a != b) met[(usize{in[a]} * n + in[b]) / 64] |= u64{1} << ((usize{in[a]} * n + in[b]) % 64);
            }
        }
    }
    first.assign(n + 1, 0u);
    for (usize a = 0; a < n; ++a) {
        for (usize b = 0; b < n; ++b) {
            if ((met[(a * n + b) / 64] >> ((a * n + b) % 64)) & 1u) beside.push_back(static_cast<u32>(b));
        }
        first[a + 1] = static_cast<u32>(beside.size());
    }
}

u32 moved_balls(std::vector<SkinBall>& kept, std::span<const SkinBall> now, double slack, std::span<const double> step,
                std::span<const u32> first, std::span<const u32> beside, u32 most_boxes, std::vector<SkinBall>& before,
                std::vector<std::pair<DVec3, DVec3>>& dirty) {
    struct Box {
        DVec3 lo{1e300, 1e300, 1e300};
        DVec3 hi{-1e300, -1e300, -1e300};
        void take(const SkinBall& b) {
            if (!(b.radius >= 0.0)) return;
            lo = DVec3{std::min(lo.x, b.centre.x - b.radius), std::min(lo.y, b.centre.y - b.radius), std::min(lo.z, b.centre.z - b.radius)};
            hi = DVec3{std::max(hi.x, b.centre.x + b.radius), std::max(hi.y, b.centre.y + b.radius), std::max(hi.z, b.centre.z + b.radius)};
        }
        bool any() const { return lo.x <= hi.x; }
    };
    // What was drawn may lie a slack past the ball kept for it (that is what the slack lets
    // by), so each box is that much larger; none for a slack that is no number.
    const double grow = slack > 0.0 ? slack : 0.0;
    const usize start = dirty.size();
    bool folded = false;
    const auto add = [&](const Box& box) {
        if (!box.any()) return;
        const DVec3 lo = box.lo - DVec3{grow, grow, grow};
        const DVec3 hi = box.hi + DVec3{grow, grow, grow};
        if (!folded && dirty.size() - start < usize{most_boxes}) {
            dirty.emplace_back(lo, hi);
            return;
        }
        if (!folded) {
            // Too many (most of it moved): one round them all from here on.
            std::pair<DVec3, DVec3> all{lo, hi};
            for (usize i = start; i < dirty.size(); ++i) {
                all.first = DVec3{std::min(all.first.x, dirty[i].first.x), std::min(all.first.y, dirty[i].first.y), std::min(all.first.z, dirty[i].first.z)};
                all.second = DVec3{std::max(all.second.x, dirty[i].second.x), std::max(all.second.y, dirty[i].second.y), std::max(all.second.z, dirty[i].second.z)};
            }
            dirty.resize(start);
            dirty.push_back(all);
            folded = true;
            return;
        }
        std::pair<DVec3, DVec3>& all = dirty[start];
        all.first = DVec3{std::min(all.first.x, lo.x), std::min(all.first.y, lo.y), std::min(all.first.z, lo.z)};
        all.second = DVec3{std::max(all.second.x, hi.x), std::max(all.second.y, hi.y), std::max(all.second.z, hi.z)};
    };
    if (kept.size() != now.size()) {
        Box all;
        for (const SkinBall& b : kept) all.take(b);
        kept.assign(now.begin(), now.end());
        for (const SkinBall& b : kept) all.take(b);
        add(all);
        return static_cast<u32>(now.size());
    }
    for (usize i = 0; i < kept.size() && i < step.size(); ++i) kept[i].drift += step[i];
    before = kept;
    u32 moved = 0;
    for (usize i = 0; i < now.size(); ++i) {
        const SkinBall& b = now[i];
        const SkinBall& was = before[i];
        const bool is = b.radius >= 0.0;
        const bool had = was.radius >= 0.0;
        if (!is && !had) continue;
        if (is && had) {
            // The furthest anything it holds went: its centre, a point of its sphere about
            // the centre (a turn in place moves the centre nowhere), what the shapes moved.
            const DVec3 d = b.centre - was.centre;
            double turned[9];
            for (usize k = 0; k < 9; ++k) turned[k] = b.turn[k] - was.turn[k];
            const double gone = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) + most_stretch(turned) * std::max(b.reach, was.reach) +
                                std::fabs(b.radius - was.radius) + std::max(b.stretch, was.stretch) * was.drift;
            if (gone <= slack) continue; // (never true for a slack or a ball that is no number: it counts as moved)
        }
        // Where it was (the shadow there goes) and where it is (one comes), each with its
        // neighbours as they were and are: two boxes, not one round both, so an arm swung
        // through a quarter turn does not dirty what lies in the corner between.
        Box from;
        Box to;
        from.take(was);
        to.take(b);
        if (i + 1 < first.size()) {
            for (u32 k = first[i]; k < first[i + 1] && k < beside.size(); ++k) {
                const u32 other = beside[k];
                if (other >= now.size()) continue;
                from.take(before[other]);
                to.take(now[other]);
            }
        }
        add(from);
        add(to);
        kept[i] = b;
        ++moved;
    }
    return moved;
}

std::vector<geometry::LodBounds> depth_bounds(const geometry::ClusterMesh& mesh) {
    std::vector<geometry::LodBounds> out(mesh.levels, geometry::LodBounds{{}, 0.0f, -1.0f});
    for (const geometry::ClusterGroup& g : mesh.groups) {
        if (geometry::is_root_group(g) || g.depth >= out.size()) continue;
        geometry::LodBounds& b = out[g.depth];
        const geometry::LodBounds& s = g.simplified;
        if (b.error < 0.0f) {
            b = s;
            continue;
        }
        // The smallest sphere around both.
        const Vec3 d = s.center - b.center;
        const float dist = length(d);
        if (dist + s.radius > b.radius) {
            if (dist + b.radius <= s.radius) {
                b.center = s.center;
                b.radius = s.radius;
            } else {
                const float r = (dist + b.radius + s.radius) * 0.5f;
                b.center = b.center + d * ((r - b.radius) / dist);
                b.radius = r;
            }
        }
        b.error = std::max(b.error, s.error);
    }
    for (geometry::LodBounds& b : out) {
        b.radius = b.radius * 1.0001f + 1e-6f; // a hair over, for rounding
    }
    return out;
}

u32 finest_depth(std::span<const geometry::LodBounds> depths, const geometry::LodView& view) {
    for (u32 d = 0; d < depths.size(); ++d) {
        if (depths[d].error >= 0.0f && geometry::projected_error(depths[d], view) > view.threshold_pixels) {
            return d;
        }
    }
    return depths.empty() ? 0 : static_cast<u32>(depths.size()) - 1;
}

} // namespace giant::render
