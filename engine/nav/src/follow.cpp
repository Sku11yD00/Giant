#include "giant/nav/follow.h"

#include <algorithm>
#include <cmath>

namespace giant::nav {

static constexpr float k_least_on = 0.3f; // of the pace it wants, kept along its way whatever pushes

namespace {

double flat_distance(const DVec3& a, const DVec3& b) { return std::hypot(b.x - a.x, b.z - a.z); }

float clean(float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; }

} // namespace

void PathFollower::set_path(std::vector<DVec3> path) {
    m_path = std::move(path);
    m_corner = m_path.size() > 1 ? 1 : 0;
}

double PathFollower::remaining(const DVec3& at) const {
    if (m_path.empty()) return 0.0;
    const usize c = std::min(m_corner, m_path.size() - 1);
    double total = flat_distance(at, m_path[c]);
    for (usize k = c + 1; k < m_path.size(); ++k) total += flat_distance(m_path[k - 1], m_path[k]);
    return total;
}

double room_of(float radius) {
    const double across = 2.0 * static_cast<double>(radius) + static_cast<double>(k_beside);
    return across * across;
}

double gather_radius(double room, float radius, float speed, double waited) {
    const double own = std::sqrt(room_of(radius));
    // (Rows of discs a width apart take up sqrt(3)/2 of its square each.)
    const double full = std::sqrt(std::max(room, 0.0) + own * own) * 0.525;
    const double lap = 2.0 * 3.14159265 * (full + own) / std::max(static_cast<double>(speed), 0.05);
    return full + 0.6 * own + own * std::max(waited - lap, 0.0) / 3.0;
}

Steering PathFollower::steer(const DVec3& at, std::span<const Neighbour> near, const FollowSettings& settings) {
    const FollowSettings d;
    // (Up to a giant's: a thousand times a person's.)
    const float speed = clean(settings.speed, 0.0f, 100.0f, d.speed);
    const float radius = clean(settings.radius, 0.05f, 1000.0f, d.radius);
    const float corner = clean(settings.corner, 0.05f, 1000.0f, d.corner);
    const float arrive = clean(settings.arrive, 0.01f, 1000.0f, d.arrive);
    const float slow = clean(settings.slow, 0.0f, 5000.0f, d.slow);
    const float avoid = clean(settings.avoid, 0.0f, 2000.0f, d.avoid);
    const float pack = std::isfinite(settings.pack) ? std::max(settings.pack, 0.0f) : d.pack;
    const double gather = std::isfinite(settings.gather) ? static_cast<double>(std::max(settings.gather, 0.0f)) : static_cast<double>(d.gather);
    Steering out;
    if (m_path.empty() || !std::isfinite(at.x) || !std::isfinite(at.z)) {
        out.arrived = m_path.empty();
        return out;
    }
    // On to the next corner once near this one, or past it (beyond it
    // along the way it was walked to: a hairpin is walked round, not cut).
    while (m_corner + 1 < m_path.size()) {
        const DVec3& c = m_path[m_corner];
        const DVec3& prev = m_corner > 0 ? m_path[m_corner - 1] : c;
        const double past = (at.x - c.x) * (c.x - prev.x) + (at.z - c.z) * (c.z - prev.z);
        if (flat_distance(at, c) <= corner || past > 0.0) {
            ++m_corner;
        } else {
            break;
        }
    }
    const DVec3& corner_target = m_path[m_corner];
    const double left_along = remaining(at);
    const bool last = m_corner + 1 == m_path.size();
    const double to_end = flat_distance(at, m_path.back());
    if (last && to_end <= arrive) {
        out.arrived = true;
        return out;
    }
    // Others of its crowd (sent to the same spot, come to rest) stand on its end or in its way to it: it
    // goes to a free place beside one of them instead (six round each, a hand's width clear) and
    // stops there, so a crowd gathers round its spot row on row. The place nearest the end of those
    // it can walk straight to between them and that no other of the crowd still walking is nearer
    // to (else several shove for one place, and none of them comes to rest), no farther out than
    // `gather`. With no such place in sight it walks round the crowd until one is.
    // (One walking past, or standing for something else, holds nothing up: `in_line`.) Only within
    // `pack` of the end: a path that is a stretch of a longer way is not ended by one standing in it.
    DVec3 goal = m_path.back();
    bool beside = false, rounding = false;
    if (last && to_end <= static_cast<double>(pack)) {
        const auto standing = [](const Neighbour& n) { return !(length(n.velocity) > 0.1f); };
        const auto touching = [&](const Neighbour& n) { return static_cast<double>(radius + clean(n.radius, 0.0f, 1000.0f, d.radius)); };
        const auto known = [](const Neighbour& n) { return std::isfinite(n.position.x) && std::isfinite(n.position.z); };
        // One standing on the straight way to `c`, or on `c` itself. (Touching one already, it walks
        // off along it or away from it.)
        const auto blocks = [&](const Neighbour& n, const DVec3& c) {
            const double wx = c.x - at.x, wz = c.z - at.z, nx = n.position.x - at.x, nz = n.position.z - at.z;
            const double w2 = wx * wx + wz * wz;
            const double clear = touching(n) - 0.02;
            const double room = std::min(clear, std::hypot(nx, nz) - 0.01);
            const double along = w2 > 1e-12 ? std::clamp((nx * wx + nz * wz) / w2, 0.0, 1.0) : 0.0;
            const double px = nx - wx * along, pz = nz - wz * along;
            return px * px + pz * pz < room * room || flat_distance(c, n.position) < clear;
        };
        bool taken = false;
        // (Against a wall, or in a corner, a crowd as many reaches up to twice as far out.)
        const auto of_crowd = [&](const Neighbour& n) {
            return !n.in_line && known(n) && standing(n) && flat_distance(n.position, m_path.back()) <= 2.5 * gather + touching(n);
        };
        for (const Neighbour& n : near) taken = taken || (of_crowd(n) && blocks(n, goal));
        if (taken) {
            const DVec3 end = goal;
            const auto clear_to = [&](const DVec3& c) {
                for (const Neighbour& n : near) {
                    if (known(n) && standing(n) && blocks(n, c)) return false;
                }
                return true;
            };
            // Another of the crowd, still walking, is nearer to it, or is all but on it and nearer the end
            // (two face to face, each after a place in the other's way, do not hold each other off): that one's.
            const auto anothers = [&](const DVec3& c) {
                const double away = flat_distance(at, c);
                for (const Neighbour& n : near) {
                    if (!known(n) || standing(n) || n.in_line) continue;
                    const double its = flat_distance(n.position, c);
                    if (its < away || (its < touching(n) && flat_distance(n.position, end) < to_end)) return true;
                }
                return false;
            };
            // (cos and sin of 0, 60 ... 300 degrees: places beside one another's make rows.)
            static constexpr double k_cos[6] = {1.0, 0.5, -0.5, -1.0, -0.5, 0.5};
            static constexpr double k_sin[6] = {0.0, 0.8660254037844386, 0.8660254037844386, 0.0, -0.8660254037844386, -0.8660254037844386};
            double best = 1e300, edge = 0.0;
            for (const Neighbour& n : near) {
                if (!of_crowd(n)) continue;
                const double apart = touching(n) + static_cast<double>(k_beside);
                edge = std::max(edge, flat_distance(n.position, end) + apart);
                for (int k = 0; k < 6; ++k) {
                    const DVec3 c{n.position.x + apart * k_cos[k], end.y, n.position.z + apart * k_sin[k]};
                    const double out_at = flat_distance(c, end);
                    // (The nearest the end; of two as near, the one nearer itself: not round the crowd for a hair.)
                    const double score = out_at + 0.05 * flat_distance(c, at);
                    if (score < best && out_at <= gather && clear_to(c) && !anothers(c)) {
                        best = score;
                        goal = c;
                        beside = true;
                    }
                }
            }
            if (beside) {
                out.beside = true;
                if (flat_distance(at, goal) <= static_cast<double>(std::min(arrive, k_beside_arrive))) {
                    out.arrived = true;
                    return out;
                }
            } else {
                // Round it, clear of those standing, the way it is already going (at first the side it comes on).
                const double bearing = std::atan2(at.z - end.z, at.x - end.x);
                if (m_side == 0) {
                    const DVec3& from = m_path[m_path.size() > 1 ? m_path.size() - 2 : 0];
                    const double cross = (from.x - end.x) * (at.z - end.z) - (from.z - end.z) * (at.x - end.x);
                    m_side = cross < 0.0 ? i8{-1} : i8{1};
                }
                const double on = bearing + static_cast<double>(m_side) * 0.6;
                goal = {end.x + edge * std::cos(on), end.y, end.z + edge * std::sin(on)};
                rounding = true;
                out.rounding = true;
            }
        }
    }
    const DVec3& target = beside || rounding ? goal : corner_target;
    const double left = beside || rounding ? flat_distance(at, goal) : left_along;
    const double tx = target.x - at.x, tz = target.z - at.z;
    const double tl = std::hypot(tx, tz);
    Vec3 dir = tl > 1e-6 ? Vec3{static_cast<float>(tx / tl), 0.0f, static_cast<float>(tz / tl)} : Vec3{};
    float want = speed;
    if (slow > 0.0f && left < slow && !rounding) want = speed * std::max(0.25f, static_cast<float>(left / slow));
    // Others near: the nearest few, by distance.
    struct Near {
        double d;
        const Neighbour* n;
    };
    Near nearest[k_max_neighbours];
    usize count = 0;
    for (const Neighbour& n : near) {
        if (!std::isfinite(n.position.x) || !std::isfinite(n.position.z)) continue;
        // (Its way to a place beside them is clear of those standing: it walks up to them.)
        if (beside && !(length(n.velocity) > 0.1f)) continue;
        // (Close to where it stops, those of its crowd farther from there give way, not it: else all hold each other off.)
        if (last && !rounding && !n.in_line && left < static_cast<double>(slow) && flat_distance(n.position, target) > left) continue;
        const double dist = flat_distance(at, n.position);
        const float reach = radius + clean(n.radius, 0.0f, 1000.0f, d.radius) + avoid;
        if (dist > reach || dist < 1e-9) continue;
        if (count < k_max_neighbours) {
            nearest[count++] = {dist, &n};
        } else {
            const auto far = std::max_element(nearest, nearest + count, [](const Near& a, const Near& b) { return a.d < b.d; });
            if (dist < far->d) *far = {dist, &n};
        }
    }
    Vec3 push{};
    bool stood_ahead = false; // one standing is in the way: stepped round, whatever that takes
    for (usize k = 0; k < count; ++k) {
        const Neighbour& n = *nearest[k].n;
        const double dist = nearest[k].d;
        const float touching = radius + clean(n.radius, 0.0f, 5.0f, d.radius);
        const Vec3 away{static_cast<float>((at.x - n.position.x) / dist), 0.0f, static_cast<float>((at.z - n.position.z) / dist)};
        // Closer is stronger: 1 at touching (more inside it), 0 at the edge of `avoid`.
        const float w = avoid > 0.0f ? std::clamp(1.0f - (static_cast<float>(dist) - touching) / avoid, 0.0f, 2.0f) : 0.0f;
        push = push + away * w;
        // One ahead, coming at it or slower: step to the right of it (both
        // do, so two meeting pass left side to left side).
        const float ahead = -dot(away, dir);
        if (ahead > 0.0f && w > 0.0f && !(length(n.velocity) > 0.1f)) stood_ahead = true;
        if (ahead > 0.3f) {
            const Vec3 right{-dir.z, 0.0f, dir.x};
            const float closing = dot(n.velocity - dir * want, dir * -1.0f);
            if (closing > -0.1f) push = push + right * (w * ahead);
        }
    }
    // Near the end, others are pushed off less (else two crowding it each
    // hold the other off; their bodies keep them apart).
    if (last && !rounding && slow > 0.0f) push = push * std::clamp(static_cast<float>((beside ? left : to_end) / slow), 0.3f, 1.0f);
    Vec3 v = dir * want + push * std::max(want, 0.5f);
    const float vl = length(v);
    if (vl > speed && vl > 0.0f) v = v * (speed / vl);
    // However it is pushed about it gets on: several in a line along a wall, each stepping aside into
    // it and back from the one before, would all stand there for good. (Not at one standing.)
    const float on = dot(v, dir), least = k_least_on * want;
    if (on < least && !stood_ahead) v = v + dir * (least - on);
    out.velocity = {v.x, 0.0f, v.z};
    return out;
}

} // namespace giant::nav
