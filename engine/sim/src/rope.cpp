#include "giant/sim/rope.h"

#include <algorithm>
#include <cmath>

namespace giant::sim {

namespace {

constexpr float k_drag = 1.1f;            // a cylinder across the wind
constexpr float k_damping = 0.012f;       // share of the speed lost a step (besides the air)
constexpr float k_still = 1e-4f;          // metres a step: not moving
constexpr u32 k_still_steps = 60;         // steps that still before it sleeps
constexpr float k_slow = 6e-4f;           // metres a step: all but still
constexpr u32 k_slow_steps = 240;         // steps that slow before it sleeps anyway
constexpr float k_calm = 0.05f;           // m/s: wind this light lets it sleep
constexpr float k_stretch = 1.002f;       // no piece ends a step longer than this, if it can be helped
constexpr u32 k_reach_rounds = 32;        // passes along and back that see to it
constexpr float k_max_blast_speed = 30.0f; // m/s a blast gives a line at most
constexpr float k_ground_grip = 0.5f;     // share of its slide a point on the ground loses a step
constexpr float k_ground_hold = 0.6f;     // how hard it holds still on the ground (of its weight)
constexpr float k_lift = 0.005f;          // metres: lifted further by the ground in a step, it gains no speed from it
constexpr u32 k_look_steps[2] = {97, 61}; // steps between looks at where it lies (two spans, so no swing keeps time with both)
constexpr float k_look_still = 0.01f;     // metres: no point further from where it lay at the last look: it rests
constexpr float k_ground_change = 0.01f;  // metres: the ground under a sleeping line moved this much: it wakes
constexpr float k_no_floor = -1.0e30f;
constexpr float k_skin = 1.0e-4f;         // metres: this little inside a solid's face is on it

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

float clamp_or(float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; }

// The shortest turn that takes unit `from` to unit `to`.
Quat turn_between(const Vec3& from, const Vec3& to) {
    const float d = dot(from, to);
    if (d > 0.999999f) return {};
    if (d < -0.999999f) {
        // Opposite: half a turn about anything square to it.
        Vec3 axis = cross(Vec3{1.0f, 0.0f, 0.0f}, from);
        if (length_squared(axis) < 1e-6f) axis = cross(Vec3{0.0f, 1.0f, 0.0f}, from);
        return quat_from_axis_angle(normalize_or_zero(axis), 3.14159265358979f);
    }
    const Vec3 c = cross(from, to);
    return normalize(Quat{c.x, c.y, c.z, 1.0f + d});
}

} // namespace

world::RopeSettings clean(const world::RopeSettings& s) {
    const world::RopeSettings d;
    world::RopeSettings c = s;
    if (!finite(s.end)) c.end = d.end;
    float span = length(c.end);
    if (span < 1e-6f) {
        c.end = d.end;
        span = length(c.end);
    }
    const float wanted = std::clamp(span, 0.05f, world::k_max_rope_span);
    if (wanted != span) c.end = c.end * (wanted / span);
    c.slack = clamp_or(s.slack, 1.0f, 3.0f, d.slack);
    c.thickness = clamp_or(s.thickness, 0.005f, 0.5f, d.thickness);
    c.weight = clamp_or(s.weight, 0.01f, 50.0f, d.weight);
    if (c.look != world::RopeLook::rope && c.look != world::RopeLook::chain) c.look = d.look;
    return c;
}

float rope_length(const world::RopeSettings& settings) {
    const world::RopeSettings c = clean(settings);
    return length(c.end) * c.slack;
}

u32 rope_points(const world::RopeSettings& settings) {
    const float n = std::ceil(rope_length(settings) / k_rope_spacing) + 1.0f;
    return static_cast<u32>(std::clamp(n, 3.0f, static_cast<float>(k_max_rope_points)));
}

void rope_at_rest(const world::RopeSettings& settings, const Vec3& down_in, std::span<Vec3> out) {
    const world::RopeSettings s = clean(settings);
    const Vec3 down = finite(down_in) && length_squared(down_in) > 1e-6f ? normalize_or_zero(down_in) : Vec3{0.0f, -1.0f, 0.0f};
    const usize n = out.size();
    const float span = length(s.end);
    // A parabola about as long as the rope (the first steps settle it into its true curve).
    const float sag = span * std::sqrt(0.375f * std::max(s.slack - 1.0f, 0.0f));
    // A slight wave to one side (none at a held end), so that what comes to
    // lie on the ground spreads over it and does not fold back along itself.
    Vec3 side = cross(down, s.end);
    if (length_squared(side) < 1e-8f * span * span) side = cross(down, Vec3{1.0f, 0.0f, 0.0f});
    if (length_squared(side) < 1e-8f) side = cross(down, Vec3{0.0f, 0.0f, 1.0f});
    side = normalize_or_zero(side) * (0.01f * span * s.slack * std::min(s.hold_end ? (s.slack - 1.0f) * 4.0f : 1.0f, 1.0f));
    for (usize i = 0; i < n; ++i) {
        const float t = n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0f;
        const Vec3 wave = i == 0 || (s.hold_end && i + 1 == n) ? Vec3{} : side * std::sin(t * 6.0f * 3.14159265f);
        out[i] = (s.hold_end ? s.end * t + down * (4.0f * sag * t * (1.0f - t)) : down * (span * s.slack * t)) + wave;
    }
}

Ropes::Line::Line(const world::RopeSettings& settings, const Vec3& down) : m_settings(clean(settings)) {
    const u32 n = rope_points(m_settings);
    m_length = length(m_settings.end) * m_settings.slack;
    m_spacing = m_length / static_cast<float>(n - 1);
    m_rest.resize(n);
    m_snapshot.resize(n);
    m_scratch.resize(n);
    m_inverse_mass.assign(n, 1.0f / (m_settings.weight * m_spacing));
    m_floor.assign(n, k_no_floor);
    for (u32 i = 0; i < n; ++i) m_rest[i] = Vec3{m_spacing * static_cast<float>(i), 0.0f, 0.0f};
    m_inverse_mass[0] = 0.0f;
    if (m_settings.hold_end) m_inverse_mass[n - 1] = 0.0f;
    reset(down);
}

void Ropes::Line::reset(const Vec3& down_in) {
    m_points.resize(m_rest.size());
    rope_at_rest(m_settings, down_in, m_points);
    m_previous = m_points;
    m_asleep = false;
    m_still_steps = 0;
    m_slow_steps = 0;
    m_look_steps = 0;
    m_looks_still = 0;
    m_grounded = 0;
    m_touching = 0;
    m_time = 0.0f;
    m_run = {1.0f, 0.0f, 0.0f};
    m_turn = {};
    bound();
}

void Ropes::Line::bound() {
    Vec3 lo = m_points[0], hi = m_points[0];
    for (const Vec3& p : m_points) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    m_center = (lo + hi) * 0.5f;
    m_radius = 0.5f * length(hi - lo) + 2.0f * m_settings.thickness;
    // The frame its pose starts from, carried on from where it was by the
    // shortest turn (kept between poses: made afresh from the straight rope
    // each time, it would spin where the rope runs back along itself).
    Vec3 run = m_points[1] - m_points[0];
    const float len = length(run);
    if (len > 1e-6f) {
        run = run * (1.0f / len);
        m_turn = normalize(turn_between(m_run, run) * m_turn);
        m_run = run;
    }
}

float Ropes::Line::advance(float dt, const Vec3& gravity, const Vec3& wind, const Vec3& up, float air_density, u32 iterations) {
    const u32 n = static_cast<u32>(m_points.size());
    const float half = 0.5f * m_settings.thickness;
    // The air's push on a piece: half rho Cd d l |v| v over its mass (weight l), so the piece's length drops out.
    const float air = 0.5f * air_density * k_drag * m_settings.thickness / m_settings.weight;
    const float most = 3.0f * m_spacing; // a point moves at most three pieces' length a step
    float moved = 0.0f;
    for (u32 i = 0; i < n; ++i) {
        if (m_inverse_mass[i] == 0.0f) {
            m_previous[i] = m_points[i];
            continue;
        }
        Vec3 v = (m_points[i] - m_previous[i]) * ((1.0f - k_damping) / dt); // m/s
        // The wind across the rope here (along it the air slips by).
        const Vec3 run = m_points[std::min(i + 1, n - 1)] - m_points[i > 0 ? i - 1 : 0];
        const float run2 = length_squared(run);
        Vec3 across = wind - v;
        if (run2 > 1e-12f) across = across - run * (dot(across, run) / run2);
        // (Never more than all of the difference in a step: the air cannot overshoot.)
        v = v + across * std::min(air * length(across) * dt, 1.0f) + gravity * dt;
        Vec3 step = v * dt;
        const float far = length(step);
        if (far > most) step = step * (most / far);
        m_previous[i] = m_points[i];
        m_points[i] = m_points[i] + step;
    }
    // What a point lying on the ground slides in a step without breaking its hold: its weight's press times the grip.
    const float stick = k_ground_hold * length(gravity) * dt * dt;
    const auto on_ground = [&](bool grips) {
        u32 lying = 0;
        for (u32 i = 0; i < n; ++i) {
            if (m_inverse_mass[i] == 0.0f || m_floor[i] <= 0.5f * k_no_floor) continue;
            const float under = m_floor[i] + half - dot(m_points[i], up);
            if (under <= -0.002f) continue; // clear of it
            ++lying;                        // on it, or all but
            if (under > 0.0f) m_points[i] = m_points[i] + up * under;
            // (Lifted far, by ground that rose or a ledge it met: it gains no speed from that.)
            if (under > k_lift) m_previous[i] = m_previous[i] + up * under;
            if (!grips) continue;
            // It grips: what it slid along the ground this step is partly lost.
            const Vec3 slid = m_points[i] - m_previous[i];
            const Vec3 level = slid - up * dot(slid, up);
            if (length_squared(level) <= stick * stick) {
                m_points[i] = m_points[i] - level; // too little to break its hold: it stays where it lay
            } else {
                m_previous[i] = m_previous[i] + level * k_ground_grip;
            }
        }
        return lying;
    };
    // The solids: a point that came in from outside stops at the face it
    // came through (found along its step, so a thin wall is not jumped)
    // and keeps its slide along it; one that began inside (a solid put
    // over it) leaves by the nearest face, gaining no speed. Against a
    // solid it grips as on the ground.
    // (Those its points could meet this step: within its sphere as it lay, and a step's move more.)
    m_active.clear();
    for (u32 k = 0; k < static_cast<u32>(m_solids.size()); ++k) {
        const float far = m_radius + most + m_solids[k].reach;
        if (length_squared(m_solids[k].center - m_center) < far * far) m_active.push_back(k);
    }
    const auto on_solids = [&](bool grips) {
        u32 against = 0;
        if (m_active.empty()) return against;
        for (u32 i = 0; i < n; ++i) {
            if (m_inverse_mass[i] == 0.0f) continue;
            bool met = false;
            for (const u32 which : m_active) {
                const Solid& solid = m_solids[which];
                const Vec3 from_centre = m_points[i] - solid.center;
                // (Where it was is a step's move from here at most: one test for both.)
                const float most_far = solid.reach + half + most;
                if (length_squared(from_centre) >= most_far * most_far) continue;
                Vec3 normal{}; // in the line's space, out of the solid
                if (solid.round) {
                    const float r = solid.half.x + half;
                    const float d2 = length_squared(from_centre);
                    if (d2 >= r * r) continue;
                    const float d = std::sqrt(d2);
                    normal = d > 1e-6f ? from_centre * (1.0f / d) : up;
                    const Vec3 out = solid.center + normal * r;
                    const bool was_in = length_squared(m_previous[i] - solid.center) < r * r;
                    if (was_in) m_previous[i] = m_previous[i] + (out - m_points[i]);
                    m_points[i] = out;
                } else {
                    const Vec3 q = rotate(solid.to_box, from_centre);
                    const float e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
                    // (Further from a face than a step's move: it neither is in nor came through.)
                    if (std::fabs(q.x) >= e[0] + most || std::fabs(q.y) >= e[1] + most || std::fabs(q.z) >= e[2] + most) continue;
                    const Vec3 q0 = rotate(solid.to_box, m_previous[i] - solid.center);
                    const float now[3] = {q.x, q.y, q.z}, was[3] = {q0.x, q0.y, q0.z};
                    // Where its step first enters the box (grown by half its thickness), if it does.
                    float enter = -1.0e30f, leave = 1.0f;
                    int face = -1;
                    // (A point lying against a face is outside it: a hair inside by rounding, it is not
                    // let through as one leaving.)
                    bool was_in = true;
                    for (int a = 0; a < 3; ++a) {
                        if (std::fabs(was[a]) >= e[a] - k_skin) was_in = false;
                        const float d = now[a] - was[a];
                        if (std::fabs(d) < 1e-9f) {
                            if (std::fabs(was[a]) >= e[a]) leave = -1.0f; // beside it all the way
                            continue;
                        }
                        float t0 = (-e[a] - was[a]) / d, t1 = (e[a] - was[a]) / d;
                        if (t0 > t1) std::swap(t0, t1);
                        if (t0 > enter) {
                            enter = t0;
                            face = a;
                        }
                        leave = std::min(leave, t1);
                    }
                    float put[3] = {now[0], now[1], now[2]};
                    if (was_in) {
                        const bool in = std::fabs(now[0]) < e[0] && std::fabs(now[1]) < e[1] && std::fabs(now[2]) < e[2];
                        if (!in) continue; // on its way out
                        face = 0;
                        for (int a = 1; a < 3; ++a) {
                            if (e[a] - std::fabs(now[a]) < e[face] - std::fabs(now[face])) face = a;
                        }
                        put[face] = now[face] < 0.0f ? -e[face] : e[face];
                        Vec3 push{};
                        (face == 0 ? push.x : face == 1 ? push.y : push.z) = put[face] - now[face];
                        m_previous[i] = m_previous[i] + rotate(conjugate(solid.to_box), push);
                    } else {
                        if (face < 0 || enter > leave || enter > 1.0f || leave < 0.0f) continue; // it misses
                        if ((now[face] - was[face]) * was[face] >= 0.0f) continue;               // moving off that face
                        put[face] = was[face] < 0.0f ? -e[face] : e[face];
                    }
                    Vec3 out_of{};
                    (face == 0 ? out_of.x : face == 1 ? out_of.y : out_of.z) = put[face] < 0.0f ? -1.0f : 1.0f;
                    const Quat from_box = conjugate(solid.to_box);
                    normal = rotate(from_box, out_of);
                    m_points[i] = solid.center + rotate(from_box, Vec3{put[0], put[1], put[2]});
                }
                met = true;
                if (!grips) continue;
                const Vec3 slid = m_points[i] - m_previous[i];
                const Vec3 along = slid - normal * dot(slid, normal);
                if (length_squared(along) <= stick * stick && dot(normal, up) > 0.7f) {
                    m_points[i] = m_points[i] - along; // lying on top of it: held as on the ground
                } else {
                    m_previous[i] = m_previous[i] + along * k_ground_grip;
                }
            }
            if (met) ++against;
        }
        return against;
    };
    (void)on_solids(true);
    (void)on_ground(true); // before the pieces pull on each other: a point pressed into it would push its neighbours along it
    for (u32 k = 0; k < iterations; ++k) {
        for (u32 i = 0; i + 1 < n; ++i) {
            const Vec3 d = m_points[i + 1] - m_points[i];
            const float len = length(d);
            const float wa = m_inverse_mass[i], wb = m_inverse_mass[i + 1];
            if (len < 1e-9f || wa + wb == 0.0f) continue;
            const Vec3 fix = d * ((len - m_spacing) / (len * (wa + wb)));
            m_points[i] = m_points[i] + fix * wa;
            m_points[i + 1] = m_points[i + 1] - fix * wb;
        }
        if (k + 1 == iterations || (k & 3u) == 3u) {
            (void)on_solids(false);
            (void)on_ground(false);
        }
    }
    // No point farther from a held end than the rope between them is long
    // (so a taut rope is straight whatever the passes above left).
    const Vec3 first = m_points[0], last = m_points[n - 1];
    for (u32 i = 1; i < n; ++i) {
        if (m_inverse_mass[i] == 0.0f) continue;
        const Vec3 d = m_points[i] - first;
        const float len = length(d), most_far = m_spacing * static_cast<float>(i);
        if (len > most_far) m_points[i] = first + d * (most_far / len);
        if (!m_settings.hold_end) continue;
        const Vec3 e = m_points[i] - last;
        const float from_end = length(e), most_end = m_spacing * static_cast<float>(n - 1 - i);
        if (from_end > most_end) m_points[i] = last + e * (most_end / from_end);
    }
    // No piece left stretched: reached along from the origin's end, then (an
    // end held) back from it and along again, until none is over (as
    // an arm reaching for a point is solved; it settles in a round or two).
    for (u32 round = 0; round < k_reach_rounds; ++round) {
        bool over = false;
        for (u32 i = 0; i + 1 < n; ++i) {
            if (m_inverse_mass[i + 1] == 0.0f) continue;
            const Vec3 d = m_points[i + 1] - m_points[i];
            const float len = length(d);
            if (len > m_spacing * k_stretch) {
                m_points[i + 1] = m_points[i] + d * (m_spacing / len);
                over = true;
            }
        }
        if (!m_settings.hold_end) break;
        for (u32 i = n - 1; i > 0; --i) {
            if (m_inverse_mass[i - 1] == 0.0f) continue;
            const Vec3 d = m_points[i - 1] - m_points[i];
            const float len = length(d);
            if (len > m_spacing * k_stretch) {
                m_points[i - 1] = m_points[i] + d * (m_spacing / len);
                over = true;
            }
        }
        if (!over) break;
    }
    // Held at both ends and all but taut, the passes can end with what is left
    // over at the first piece: shared among them all instead (reached along
    // from the origin's end once more, and each point put between the two
    // answers by how far along it is).
    if (m_settings.hold_end && length(m_points[1] - m_points[0]) > m_spacing * k_stretch) {
        m_scratch = m_points;
        for (u32 i = 0; i + 2 < n; ++i) {
            const Vec3 d = m_scratch[i + 1] - m_scratch[i];
            const float len = length(d);
            if (len > m_spacing) m_scratch[i + 1] = m_scratch[i] + d * (m_spacing / len);
        }
        for (u32 i = 1; i + 1 < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n - 1);
            m_points[i] = m_scratch[i] * (1.0f - t) + m_points[i] * t;
        }
    }
    m_touching = on_solids(true);
    m_grounded = on_ground(true); // (its grip as it lands and as it ends the step, not at each pass between)
    for (u32 i = 0; i < n; ++i) {
        if (!finite(m_points[i])) return -1.0f;
        moved = std::max(moved, length(m_points[i] - m_previous[i]));
    }
    return moved;
}

void Ropes::Line::skin(std::vector<Mat4>& out) const {
    const u32 n = static_cast<u32>(m_points.size());
    out.resize(n);
    // The straight rope lies along x; its first point's frame is kept (bound()).
    Quat turn = m_turn;
    Vec3 before = m_run;
    for (u32 i = 0; i < n; ++i) {
        if (i > 0) {
            // The way the rope runs here: between its neighbours.
            Vec3 run = m_points[std::min(i + 1, n - 1)] - m_points[i - 1];
            const float len = length(run);
            run = len > 1e-6f ? run * (1.0f / len) : before;
            // Carried on from the point before by the shortest turn: no twist comes in.
            turn = normalize(turn_between(before, run) * turn);
            before = run;
        }
        const Vec3 x = rotate(turn, Vec3{1.0f, 0.0f, 0.0f});
        const Vec3 y = rotate(turn, Vec3{0.0f, 1.0f, 0.0f});
        const Vec3 z = rotate(turn, Vec3{0.0f, 0.0f, 1.0f});
        Mat4 m;
        const Vec3 cols[3] = {x, y, z};
        for (int k = 0; k < 3; ++k) {
            m.at(0, k) = cols[k].x;
            m.at(1, k) = cols[k].y;
            m.at(2, k) = cols[k].z;
        }
        // p = R * rest + t.
        const Vec3 rest = m_rest[i];
        const Vec3 turned = x * rest.x + y * rest.y + z * rest.z;
        m.at(0, 3) = m_points[i].x - turned.x;
        m.at(1, 3) = m_points[i].y - turned.y;
        m.at(2, 3) = m_points[i].z - turned.z;
        out[i] = m;
    }
}

void Ropes::set(world::EntityId id, const world::RopeSettings& settings, const world::Transform& place) {
    world::Transform t = place;
    if (!std::isfinite(t.position.x) || !std::isfinite(t.position.y) || !std::isfinite(t.position.z)) t.position = {};
    t.rotation = normalize(t.rotation);
    if (!std::isfinite(t.rotation.w) || !std::isfinite(t.rotation.x) || !std::isfinite(t.rotation.y) || !std::isfinite(t.rotation.z)) {
        t.rotation = {};
    }
    const world::RopeSettings s = clean(settings);
    auto it = m_lines.find(id);
    if (it == m_lines.end() || !(it->second.settings() == s)) {
        Line fresh(s, rotate(conjugate(t.rotation), Vec3{0.0f, -1.0f, 0.0f}));
        // Its version moves on from the line it replaces: never the same twice.
        if (it != m_lines.end()) fresh.m_version = it->second.m_version + 1;
        m_lines.insert_or_assign(id, std::move(fresh));
        it = m_lines.find(id);
    }
    auto p = m_places.find(id);
    if (p == m_places.end() || !(p->second.position == t.position && p->second.rotation == t.rotation)) {
        m_places[id] = t;
        it->second.wake();
    }
    it->second.m_solids_of = 0; // made again or moved: its solids gathered afresh
}

void Ropes::remove(world::EntityId id) {
    m_lines.erase(id);
    m_places.erase(id);
}

void Ropes::clear() {
    m_lines.clear();
    m_places.clear();
}

void Ropes::wake_near(const RopeSolid& solid) {
    const float reach = solid.round ? solid.half.x : length(solid.half);
    for (auto& [id, line] : m_lines) {
        const world::Transform& place = m_places.at(id);
        const DVec3 d = solid.center - place.position;
        const double most = static_cast<double>(reach + line.m_length) + 1.0;
        if (d.x * d.x + d.y * d.y + d.z * d.z <= most * most) line.wake();
    }
}

bool Ropes::set_solid(world::EntityId id, const RopeSolid& solid) {
    RopeSolid s = solid;
    s.rotation = normalize(s.rotation);
    s.half = {std::fabs(s.half.x), std::fabs(s.half.y), std::fabs(s.half.z)};
    const bool good = std::isfinite(s.center.x) && std::isfinite(s.center.y) && std::isfinite(s.center.z) && finite(s.half) &&
                      std::isfinite(s.rotation.w) && std::isfinite(s.rotation.x) && std::isfinite(s.rotation.y) &&
                      std::isfinite(s.rotation.z) && std::max({s.half.x, s.half.y, s.half.z}) <= 1.0e6f;
    const auto it = m_solid_list.find(id);
    if (!good || (it == m_solid_list.end() && m_solid_list.size() >= k_max_rope_solids)) {
        remove_solid(id);
        return false;
    }
    if (it != m_solid_list.end()) {
        const RopeSolid& was = it->second;
        if (was.center == s.center && was.rotation == s.rotation && was.half == s.half && was.round == s.round) return true;
        wake_near(was); // what leant on it where it was
        it->second = s;
    } else {
        m_solid_list.emplace(id, s);
    }
    wake_near(s);
    ++m_solids_changed;
    return true;
}

void Ropes::remove_solid(world::EntityId id) {
    const auto it = m_solid_list.find(id);
    if (it == m_solid_list.end()) return;
    wake_near(it->second);
    m_solid_list.erase(it);
    ++m_solids_changed;
}

void Ropes::clear_solids() {
    if (m_solid_list.empty()) return;
    m_solid_list.clear();
    ++m_solids_changed;
    for (auto& [id, line] : m_lines) line.wake();
}

void Ropes::gather(Line& line, const world::Transform& place) {
    line.m_solids_of = m_solids_changed;
    line.m_solids.clear();
    m_solids_near.clear();
    // What a point of it can reach: no further from its first than it is long.
    const float length_of = line.m_length + line.m_settings.thickness;
    for (const auto& [id, solid] : m_solid_list) {
        const float reach = solid.round ? solid.half.x : length(solid.half);
        const DVec3 d = solid.center - place.position;
        const float far = static_cast<float>(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)) - reach;
        if (far <= length_of) m_solids_near.push_back({far, &solid});
    }
    if (m_solids_near.size() > k_max_line_solids) {
        std::partial_sort(m_solids_near.begin(), m_solids_near.begin() + k_max_line_solids, m_solids_near.end());
        m_solids_near.resize(k_max_line_solids);
    }
    const Quat back = conjugate(place.rotation);
    for (const auto& [far, solid] : m_solids_near) {
        const DVec3 d = solid->center - place.position;
        Line::Solid local;
        local.center = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        local.to_box = normalize(conjugate(solid->rotation) * place.rotation);
        local.half = solid->half;
        local.round = solid->round;
        local.reach = solid->round ? solid->half.x : length(solid->half);
        line.m_solids.push_back(local);
    }
}

void Ropes::step(double seconds, const WindState& wind, const DVec3& camera, const Ground* ground, JobSystem* jobs) {
    m_stats.simulated = 0;
    m_stats.asleep = 0;
    m_stats.steps = 0;
    m_stats.grounded = 0;
    m_stats.touching = 0;
    if (!std::isfinite(seconds) || seconds <= 0.0) return;
    const float dt = clamp_or(m_settings.step_seconds, 1.0f / 480.0f, 1.0f / 15.0f, 1.0f / 60.0f);
    const float most = dt * static_cast<float>(std::max(m_settings.max_steps, 1u));
    const double reach = m_settings.distance;
    m_near.clear();
    for (const auto& [id, place] : m_places) {
        // (From the nearest of the line's sphere: a long rope's far end is still in reach.)
        const Line& line = m_lines.at(id);
        const Vec3 c = rotate(place.rotation, line.m_center);
        const DVec3 d = place.position + DVec3{static_cast<double>(c.x), static_cast<double>(c.y), static_cast<double>(c.z)} - camera;
        const double far = std::max(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) - static_cast<double>(line.m_radius), 0.0);
        if (far <= reach) m_near.push_back({far, id});
    }
    std::sort(m_near.begin(), m_near.end());
    m_moving.clear();
    m_wind.clear();
    m_down.clear();
    m_up.clear();
    u32 points = 0;
    const bool has_ground = ground != nullptr && static_cast<bool>(*ground);
    const float added = static_cast<float>(std::min(seconds, static_cast<double>(most)));
    u32 sleeping = 0; // in reach, so far
    for (const auto& [far, id] : m_near) {
        Line& s = m_lines.at(id);
        if (m_moving.size() >= m_settings.max_simulated) {
            if (s.m_asleep) {
                ++m_stats.asleep;
                m_stats.grounded += s.m_grounded; // (lying still, it lies there yet)
                m_stats.touching += s.m_touching;
            }
            continue;
        }
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        // The wind at the line's middle, in its space.
        const Vec3 middle = rotate(place.rotation, s.m_center);
        Vec3 local_wind = rotate(back, wind_at(wind, place.position + DVec3{static_cast<double>(middle.x), static_cast<double>(middle.y),
                                                                          static_cast<double>(middle.z)}));
        if (!finite(local_wind)) local_wind = {};
        if (length(local_wind) > k_calm) s.wake();
        const auto floor_under = [&](u32 i) {
            const Vec3 w = rotate(place.rotation, s.m_points[i]);
            const std::optional<double> h = (*ground)(place.position.x + static_cast<double>(w.x), place.position.z + static_cast<double>(w.z));
            return h && std::isfinite(*h) ? static_cast<float>(*h - place.position.y) : k_no_floor;
        };
        if (s.m_asleep && has_ground && sleeping++ == m_looked) {
            // One sleeping line a frame, each in its turn: has the ground under it changed (dug, raised, only now loaded)?
            for (u32 i = 0; i < static_cast<u32>(s.m_points.size()); ++i) {
                const float now = floor_under(i), was = s.m_floor[i];
                const bool is = now > 0.5f * k_no_floor, had = was > 0.5f * k_no_floor;
                if (is != had || (is && std::fabs(now - was) > k_ground_change)) {
                    s.wake();
                    break;
                }
            }
        }
        if (s.m_asleep) {
            ++m_stats.asleep;
            m_stats.grounded += s.m_grounded;
            m_stats.touching += s.m_touching;
            continue;
        }
        const u32 count = static_cast<u32>(s.m_points.size());
        if (!m_moving.empty() && points + count > m_settings.max_points) continue;
        points += count;
        const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f});
        // The ground under each point as it lies now (a frame's move behind at most: it moves a piece's length a step).
        // (Not asked for on a frame too short for it to take a step.)
        if (std::min(s.m_time, dt) + added >= dt) {
            for (u32 i = 0; i < count; ++i) s.m_floor[i] = has_ground ? floor_under(i) : k_no_floor;
        }
        if (s.m_solids_of != m_solids_changed) gather(s, place);
        m_moving.push_back(&s);
        m_wind.push_back(local_wind);
        m_down.push_back(up * -clamp_or(m_settings.gravity, 0.0f, 100.0f, 9.81f));
        m_up.push_back(up);
    }
    m_looked = sleeping > 0 ? (m_looked + 1) % sleeping : 0;
    // Lines out of reach drop the time they would have stepped.
    for (auto& [id, s] : m_lines) s.m_time = std::min(s.m_time, dt);
    const u32 iterations = std::clamp(m_settings.iterations, 1u, 64u);
    const float air = clamp_or(m_settings.air_density, 0.0f, 10.0f, 1.2f);
    std::vector<u32>& steps = m_steps;
    std::vector<u8>& broke = m_broke;
    steps.assign(m_moving.size(), 0u);
    broke.assign(m_moving.size(), 0u);
    const auto run = [&](usize begin, usize end) {
        for (usize k = begin; k < end; ++k) {
            Line& s = *m_moving[k];
            s.m_time = std::min(s.m_time + added, most);
            float moved = 0.0f;
            u32 taken = 0;
            while (s.m_time >= dt) {
                s.m_time -= dt;
                const float m = s.advance(dt, m_down[k], m_wind[k], m_up[k], air, iterations);
                ++taken;
                if (m < 0.0f) {
                    broke[k] = 1;
                    s.reset(m_down[k]);
                    break;
                }
                moved = std::max(moved, m);
                // Still, or (lying on the ground, its pieces pressing on
                // each other) all but still for much longer: it sleeps.
                s.m_still_steps = m < k_still ? s.m_still_steps + 1 : 0;
                s.m_slow_steps = m < k_slow ? s.m_slow_steps + 1 : 0;
                // Or (held up by ground its length cannot quite follow, trembling
                // on it) no further from where it lay two looks running.
                bool rests = false;
                if (s.m_look_steps == 0) s.m_snapshot = s.m_points;
                if (++s.m_look_steps >= k_look_steps[s.m_looks_still & 1u]) {
                    float far = 0.0f;
                    for (usize i = 0; i < s.m_points.size(); ++i) far = std::max(far, length_squared(s.m_points[i] - s.m_snapshot[i]));
                    s.m_looks_still = far < k_look_still * k_look_still ? s.m_looks_still + 1 : 0;
                    s.m_look_steps = 0;
                    rests = s.m_looks_still >= 2;
                }
                if ((s.m_still_steps >= k_still_steps || s.m_slow_steps >= k_slow_steps || rests) && length(m_wind[k]) <= k_calm) {
                    s.m_asleep = true;
                    break;
                }
            }
            steps[k] = taken;
            if (taken > 0) {
                s.bound();
                if (moved > 0.0f || broke[k] != 0) ++s.m_version;
            }
        }
    };
    if (jobs != nullptr && m_moving.size() > 1) {
        jobs->parallel_for(m_moving.size(), 1, run);
    } else {
        run(0, m_moving.size());
    }
    m_stats.simulated = static_cast<u32>(m_moving.size());
    for (usize k = 0; k < m_moving.size(); ++k) {
        m_stats.steps += steps[k];
        m_stats.resets += broke[k];
        m_stats.grounded += m_moving[k]->m_grounded;
        m_stats.touching += m_moving[k]->m_touching;
    }
}

void Ropes::push(const DVec3& at, float radius, const Vec3& velocity) {
    if (!std::isfinite(radius) || radius <= 0.0f || !finite(velocity) || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) {
        return;
    }
    const float dt = clamp_or(m_settings.step_seconds, 1.0f / 480.0f, 1.0f / 15.0f, 1.0f / 60.0f);
    for (auto& [id, s] : m_lines) {
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        const DVec3 d = at - place.position;
        const Vec3 local = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        if (length(local - s.m_center) > s.m_radius + radius) continue;
        const Vec3 dv = rotate(back, velocity);
        bool any = false;
        for (usize i = 0; i < s.m_points.size(); ++i) {
            if (s.m_inverse_mass[i] == 0.0f) continue;
            const float dist = length(s.m_points[i] - local);
            if (dist >= radius) continue;
            // A change of speed is a change of where it was a step ago.
            s.m_previous[i] = s.m_previous[i] - dv * ((1.0f - dist / radius) * dt);
            any = true;
        }
        if (any) s.wake();
    }
}

void Ropes::blast(const DVec3& at, float radius, float impulse) {
    if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(impulse) || impulse <= 0.0f || !std::isfinite(at.x) || !std::isfinite(at.y) ||
        !std::isfinite(at.z)) {
        return;
    }
    const float dt = clamp_or(m_settings.step_seconds, 1.0f / 480.0f, 1.0f / 15.0f, 1.0f / 60.0f);
    for (auto& [id, s] : m_lines) {
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        const DVec3 d = at - place.position;
        const Vec3 local = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        if (length(local - s.m_center) > s.m_radius + radius) continue;
        const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f}); // at the very centre: upwards
        const float speed = std::min(impulse / (s.m_settings.weight * s.m_length), k_max_blast_speed);
        bool any = false;
        for (usize i = 0; i < s.m_points.size(); ++i) {
            if (s.m_inverse_mass[i] == 0.0f) continue;
            const Vec3 away = s.m_points[i] - local;
            const float dist = length(away);
            if (dist >= radius) continue;
            const Vec3 dir = dist > 1e-4f ? away * (1.0f / dist) : up;
            s.m_previous[i] = s.m_previous[i] - dir * (speed * (1.0f - dist / radius) * dt);
            any = true;
        }
        if (any) s.wake();
    }
}

const Ropes::Line* Ropes::find(world::EntityId id) const {
    const auto it = m_lines.find(id);
    return it == m_lines.end() ? nullptr : &it->second;
}

const world::Transform* Ropes::place(world::EntityId id) const {
    const auto it = m_places.find(id);
    return it == m_places.end() ? nullptr : &it->second;
}

RopeStats Ropes::stats() const {
    RopeStats s = m_stats;
    s.lines = static_cast<u32>(m_lines.size());
    s.solids = static_cast<u32>(m_solid_list.size());
    return s;
}

} // namespace giant::sim
