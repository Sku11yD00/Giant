#include "hull_contact.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace giant::sim {

namespace {

using Point = std::array<float, 2>;
using Outline = std::vector<Point>; // convex, counter-clockwise

// Metres inside each piece its outline is taken: a kept hull's corners are off the true face by a little.
// And no more than a share of the thinner one's thickness: across a cut that leans, two outlines lie aside of each other.
constexpr float k_inside = 0.015f;
constexpr float k_inside_share = 0.1f;

struct Span {
    float lo = std::numeric_limits<float>::max();
    float hi = -std::numeric_limits<float>::max();
};
Span along(std::span<const Vec3> corners, const Vec3& way) {
    Span s;
    for (const Vec3& c : corners) {
        const float d = dot(c, way);
        s.lo = std::min(s.lo, d);
        s.hi = std::max(s.hi, d);
    }
    return s;
}

float turn(const Point& o, const Point& a, const Point& b) {
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
}

Outline outline_of(Outline points) {
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());
    if (points.size() < 3) return {};
    Outline out(points.size() * 2);
    usize n = 0;
    for (const Point& p : points) {
        while (n >= 2 && turn(out[n - 2], out[n - 1], p) <= 0.0f) --n;
        out[n++] = p;
    }
    const usize lower = n + 1;
    for (usize i = points.size() - 1; i-- > 0;) {
        while (n >= lower && turn(out[n - 2], out[n - 1], points[i]) <= 0.0f) --n;
        out[n++] = points[i];
    }
    out.resize(n - 1);
    return out.size() < 3 ? Outline{} : out;
}

// The hull cut across `way`, `far` along it, seen along `u` and `v`.
Outline slice(const HullFaces& hull, const Vec3& way, float far, const Vec3& u, const Vec3& v) {
    Outline points;
    for (const auto& [i, j] : hull.edges) {
        const Vec3 &p = hull.corners[i], &q = hull.corners[j];
        const float a = dot(p, way) - far, b = dot(q, way) - far;
        if ((a > 0.0f) == (b > 0.0f)) continue;
        const Vec3 x = p + (q - p) * (a / (a - b));
        points.push_back({dot(x, u), dot(x, v)});
    }
    return outline_of(std::move(points));
}

Outline shared(Outline a, const Outline& b) {
    Outline next;
    for (usize i = 0; i < b.size() && !a.empty(); ++i) {
        const Point &p = b[i], &q = b[(i + 1) % b.size()];
        next.clear();
        for (usize k = 0; k < a.size(); ++k) {
            const Point &x = a[k], &y = a[(k + 1) % a.size()];
            const float s = turn(p, q, x), t = turn(p, q, y);
            if (s >= 0.0f) next.push_back(x);
            if ((s >= 0.0f) != (t >= 0.0f)) {
                const float f = s / (s - t);
                next.push_back({x[0] + (y[0] - x[0]) * f, x[1] + (y[1] - x[1]) * f});
            }
        }
        std::swap(a, next);
    }
    return b.empty() ? Outline{} : a;
}

} // namespace

HullContact hull_contact(const HullFaces& a, const HullFaces& b, float near) {
    HullContact out;
    out.apart = -std::numeric_limits<float>::max();
    if (a.normals.empty() || b.normals.empty()) return out;
    // The face with the most room before it: two convex pieces cut from one thing share a face.
    Vec3 way{}; // from a to b
    Span on_a, on_b;
    const auto look = [&](const Vec3& n) {
        const Span x = along(a.corners, n), y = along(b.corners, n);
        if (const float room = y.lo - x.hi; room > out.apart) {
            out.apart = room;
            way = n;
            on_a = x;
            on_b = y;
        }
    };
    for (const Vec3& n : a.normals) {
        look(n);
        if (out.apart > near) return out;
    }
    for (const Vec3& n : b.normals) {
        look(n * -1.0f);
        if (out.apart > near) return out;
    }
    const Vec3 size{std::fabs(way.x), std::fabs(way.y), std::fabs(way.z)};
    out.axis = size.x >= size.y && size.x >= size.z ? u8{0} : size.y >= size.z ? u8{1} : u8{2};
    const auto unit = [](u32 axis) { return Vec3{axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f}; };
    const Vec3 first = unit((out.axis + 1u) % 3u);
    Vec3 u = first - way * dot(way, first);
    u = u * (1.0f / length(u));
    const Vec3 v = cross(way, u);
    const float deep = std::max(0.0f, -out.apart);
    const float inside = std::min(k_inside, k_inside_share * std::min(a.thin, b.thin));
    const float far_a = std::max(on_a.hi - deep - inside, (on_a.lo + on_a.hi) * 0.5f);
    const float far_b = std::min(on_b.lo + deep + inside, (on_b.lo + on_b.hi) * 0.5f);
    const Outline patch = shared(slice(a, way, far_a, u, v), slice(b, way, far_b, u, v));
    if (patch.size() < 3) return out;
    // (From a corner of its own: near it the numbers are small, and exact.)
    const Point from = patch.front();
    float mu = 0.0f, mv = 0.0f;
    Span su, sv;
    for (usize i = 0; i < patch.size(); ++i) {
        const Point p{patch[i][0] - from[0], patch[i][1] - from[1]};
        const Point& next = patch[(i + 1) % patch.size()];
        const Point q{next[0] - from[0], next[1] - from[1]};
        const float c = (p[0] * q[1] - p[1] * q[0]) * 0.5f;
        out.area += c;
        mu += c * (p[0] + q[0]) / 3.0f;
        mv += c * (p[1] + q[1]) / 3.0f;
        su = {std::min(su.lo, p[0]), std::max(su.hi, p[0])};
        sv = {std::min(sv.lo, p[1]), std::max(sv.hi, p[1])};
    }
    const float w = su.hi - su.lo, h = sv.hi - sv.lo;
    if (!(out.area > 1.0e-10f) || !(w * h > 0.0f)) {
        out.area = 0.0f;
        return out;
    }
    const float less = std::sqrt(std::min(1.0f, out.area / (w * h)));
    out.wide[0] = w * less;
    out.wide[1] = h * less;
    out.at = way * ((on_a.hi + on_b.lo) * 0.5f) + u * (from[0] + mu / out.area) + v * (from[1] + mv / out.area);
    return out;
}

} // namespace giant::sim
